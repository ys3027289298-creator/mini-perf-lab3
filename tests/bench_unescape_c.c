/*
 * 纯 C 还原内核 A/B 基准（make bench-unescape-c）：
 *   new  = src/unescape_html.c 的五实体 SSE2 内核（len_n + n 两遍）
 *   abi  = p3_unescape_html  NUL 结尾 ABI（内部同新内核）
 *   old  = src/perf3.c 的 p3_unescape_html_legacy（四实体 strncmp 链）
 * 夹具与 bench/bench_unescape_accept.py 同分布：长度恰好 n 的五实体
 * 前端上报转义串（约每 200 字符注入一个，循环五种实体）。
 * 预热后取 min / median（ns），并逐档核对三者输出一致（old 只含四实体
 * 时；五实体夹具里 old 会保留 &#39;，所以正确性只在新/abi 间对账）。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "perf3.h"

static double now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static const char FILLER[] =
    "Frontend report line with ordinary words, numbers 12345, punctuation "
    "like commas and periods; payload text carried from the web client. ";

static char *make_reported(size_t n)
{
    static const char *ents[5] = { "&amp;", "&lt;", "&gt;", "&quot;", "&#39;" };
    static const char chars[5] = { '&', '<', '>', '"', '\'' };
    size_t k = n / 200;
    if (k == 0 && n >= 12) k = 1;
    long expansion = 0;
    for (size_t j = 0; j < k; j++) expansion += (long)strlen(ents[j % 5]) - 1;
    size_t raw_len = n - (size_t)expansion;
    char *raw = malloc(raw_len + 1);
    size_t fl = strlen(FILLER);
    for (size_t i = 0; i < raw_len; i++) raw[i] = FILLER[i % fl];
    raw[raw_len] = 0;
    for (size_t j = 0; j < k; j++)
        raw[(100 + j * 173) % raw_len] = chars[j % 5];
    char *s = malloc(n + 1);
    size_t w = 0;
    for (size_t i = 0; i < raw_len; ) {
        const char *e = NULL;
        for (int t = 0; t < 5; t++)
            if ((unsigned char)raw[i] == (unsigned char)chars[t]) { e = ents[t]; break; }
        if (e) { size_t l = strlen(e); memcpy(s + w, e, l); w += l; i++; }
        else s[w++] = raw[i++];
    }
    s[w] = 0;
    free(raw);
    return s;
}

static int cmp_double(const void *a, const void *b)
{
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static void sample_new(const char *s, size_t n, char *out, size_t cap, int reps,
                       double *pmin, double *pmed)
{
    double *ts = malloc(sizeof(double) * (size_t)reps);
    size_t need = p3_unescape_html_len_n(s, n);
    for (int i = 0; i < 200; i++) p3_unescape_html_n(s, n, out, cap);
    for (int i = 0; i < reps; i++) {
        double t0 = now_ns();
        p3_unescape_html_len_n(s, n);
        p3_unescape_html_n(s, n, out, need + 1);
        ts[i] = now_ns() - t0;
    }
    qsort(ts, (size_t)reps, sizeof(double), cmp_double);
    *pmin = ts[0]; *pmed = ts[reps / 2];
    free(ts);
}

static void sample_abi(const char *s, char *out, size_t cap, int reps,
                       double *pmin, double *pmed)
{
    double *ts = malloc(sizeof(double) * (size_t)reps);
    for (int i = 0; i < 200; i++) p3_unescape_html(s, out, cap);
    for (int i = 0; i < reps; i++) {
        double t0 = now_ns();
        p3_unescape_html(s, out, cap);
        ts[i] = now_ns() - t0;
    }
    qsort(ts, (size_t)reps, sizeof(double), cmp_double);
    *pmin = ts[0]; *pmed = ts[reps / 2];
    free(ts);
}

static void sample_old(const char *s, char *out, size_t cap, int reps,
                       double *pmin, double *pmed)
{
    double *ts = malloc(sizeof(double) * (size_t)reps);
    for (int i = 0; i < 200; i++) p3_unescape_html_legacy(s, out, cap);
    for (int i = 0; i < reps; i++) {
        double t0 = now_ns();
        p3_unescape_html_legacy(s, out, cap);
        ts[i] = now_ns() - t0;
    }
    qsort(ts, (size_t)reps, sizeof(double), cmp_double);
    *pmin = ts[0]; *pmed = ts[reps / 2];
    free(ts);
}

int main(void)
{
    setbuf(stdout, NULL);
    size_t sizes[] = { 2400, 100000, 1000000 };
    int reps[] = { 20000, 500, 100 };
    for (int t = 0; t < 3; t++) {
        size_t n = sizes[t];
        int r = reps[t];
        char *s = make_reported(n);
        char *out_new = malloc(n + 1);
        char *out_abi = malloc(n + 1);
        char *out_old = malloc(n + 1);
        size_t kn = p3_unescape_html_n(s, n, out_new, n + 1);
        size_t ka = p3_unescape_html(s, out_abi, n + 1);
        size_t ko = p3_unescape_html_legacy(s, out_old, n + 1);
        printf("n=%-8zu new_out=%-8zu abi_out=%-8zu legacy_out=%-8zu "
               "new==abi: %s\n",
               n, kn, ka, ko, kn == ka && memcmp(out_new, out_abi, kn) == 0 ? "yes" : "NO");

        double mn, md, an, am, on, om;
        sample_new(s, n, out_new, n + 1, r, &mn, &md);
        sample_abi(s, out_abi, n + 1, r, &an, &am);
        int old_reps = r > 1000 ? r / 4 : r;
        sample_old(s, out_old, n + 1, old_reps, &on, &om);
        printf("  new SSE2  min=%9.1f ns  med=%9.1f ns   (%.3f us / %.3f us)\n",
               mn, md, mn / 1000.0, md / 1000.0);
        printf("  abi       min=%9.1f ns  med=%9.1f ns   (%.3f us / %.3f us)\n",
               an, am, an / 1000.0, am / 1000.0);
        printf("  legacy    min=%9.1f ns  med=%9.1f ns   (%.3f us / %.3f us)  "
               "new vs old min %.1fx\n",
               on, om, on / 1000.0, om / 1000.0, on / mn);
        free(s); free(out_new); free(out_abi); free(out_old);
    }
    printf("BENCH_UNESCAPE_C DONE\n");
    return 0;
}
