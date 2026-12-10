/*
 * HTML 转义 C 核心基准（不含 Python 封送）：
 *   对照 p3_escape_html_legacy（旧朴素实现）与 p3_escape_html（SSE2 快路径）。
 * 档位对应题面：2400 字符渲染串、100 万字符长串，外加纯文本与
 * 全特殊字符最坏展开。min-of-K 报告，最接近无干扰的核心成本。
 *
 * 用法：./build/plain/bench_escape_c
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "perf3.h"

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* 计时一次核心调用；缓冲复用（核心成本），K 次取 min / 中位。 */
static void measure(const char *name, const char *s, size_t n,
                    size_t cap, int K,
                    size_t (*fn)(const char *, char *, size_t)) {
    char *buf = malloc(cap);
    double *t = malloc((size_t)K * sizeof(double));
    if (!buf || !t) { printf("oom\n"); exit(2); }
    for (int r = 0; r < K / 4 + 10; r++) fn(s, buf, cap); /* 预热 */
    size_t out = 0;
    for (int r = 0; r < K; r++) {
        double a = now_s();
        out = fn(s, buf, cap);
        double b = now_s();
        t[r] = b - a;
    }
    qsort(t, (size_t)K, sizeof(double), cmp_double);
    printf("  %-26s n=%7zu out=%7zu  min=%9.3f us  p50=%9.3f us\n",
           name, n, out, t[0] * 1e6, t[K / 2] * 1e6);
    free(t);
    free(buf);
}

static size_t run_fast(const char *s, char *o, size_t c) { return p3_escape_html(s, o, c); }
static size_t run_legacy(const char *s, char *o, size_t c) { return p3_escape_html_legacy(s, o, c); }

static char *make_sparse(size_t n) {
    const char *filler =
        "Rendered server template line with ordinary words, numbers 12345, "
        "and punctuation like commas, periods; filler text for the render path. ";
    size_t fl = strlen(filler);
    char *s = malloc(n + 1);
    for (size_t i = 0; i < n; i++) s[i] = filler[i % fl];
    static const char sp[] = { '&', '<', '>', '"' };
    size_t nspec = n / 200; /* 约每 200 字符一个特殊字符 */
    for (size_t k = 0; k < nspec; k++) {
        size_t pos = (100 + k * 173) % n;
        s[pos] = sp[k % 4];
    }
    s[n] = 0;
    return s;
}

static char *make_plain(size_t n) {
    char *s = malloc(n + 1);
    memset(s, 'a', n);
    s[n] = 0;
    return s;
}

static char *make_dense2400(void) {
    const char *base =
        "<div class=\"card\"><h2>title &amp; body</h2>"
        "<p>Price < 100 and qty > 3</p>"
        "<a href=\"/x?a=1&amp;b=2\">link</a></div>";
    size_t bl = strlen(base);
    char *s = malloc(2401);
    for (int i = 0; i < 2400; i++) s[i] = base[i % bl];
    s[2400] = 0;
    return s;
}

static char *make_allquote(size_t n) {
    char *s = malloc(n + 1);
    memset(s, '"', n);
    s[n] = 0;
    return s;
}

int main(void) {
    setbuf(stdout, NULL);
    printf("HTML escape C core benchmark (gcc %s, -O2, min-of-K)\n", __VERSION__);

    char *sp24 = make_sparse(2400);
    char *pl24 = make_plain(2400);
    char *dn24 = make_dense2400();
    char *sp1m = make_sparse(1000000);
    char *pl1m = make_plain(1000000);
    char *q1m  = make_allquote(1000000);

    printf("\n[2400 chars, spec small tier]\n");
    measure("legacy sparse2400", sp24, 2400, 6 * 2400 + 1, 500, run_legacy);
    measure("fast   sparse2400", sp24, 2400, 6 * 2400 + 1, 500, run_fast);
    measure("legacy plain2400", pl24, 2400, 6 * 2400 + 1, 500, run_legacy);
    measure("fast   plain2400", pl24, 2400, 6 * 2400 + 1, 500, run_fast);
    measure("legacy dense2400", dn24, 2400, 6 * 2400 + 1, 500, run_legacy);
    measure("fast   dense2400", dn24, 2400, 6 * 2400 + 1, 500, run_fast);

    printf("\n[1,000,000 chars, spec big tier; limit 400 us end-to-end Python]\n");
    measure("legacy sparse1M", sp1m, 1000000, 6 * 1000000 + 1, 60, run_legacy);
    measure("fast   sparse1M", sp1m, 1000000, 6 * 1000000 + 1, 60, run_fast);
    measure("legacy plain1M", pl1m, 1000000, 6 * 1000000 + 1, 60, run_legacy);
    measure("fast   plain1M", pl1m, 1000000, 6 * 1000000 + 1, 60, run_fast);
    measure("legacy all-quote1M", q1m, 1000000, 6 * 1000000 + 1, 30, run_legacy);
    measure("fast   all-quote1M", q1m, 1000000, 6 * 1000000 + 1, 30, run_fast);

    free(sp24); free(pl24); free(dn24); free(sp1m); free(pl1m); free(q1m);
    printf("\nDone.\n");
    return 0;
}
