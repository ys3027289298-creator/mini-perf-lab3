/* perf4 C 微基准：内核级耗时（紧凑循环、best/median）+ 现状慢核对比。
 * 输出人类可读表格，并在最后打印一行 `JSON {...}` 供 bench/bench_rev.py 解析。 */
#include "perf4.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

static int is_ws(unsigned char c) {
    return c == ' ' || (unsigned)(c - 9) <= 4;
}

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* ---------- 夹具 ---------- */
static uint64_t rng = 0xC0FFEE123456789ULL;
static uint64_t xr(void) {
    uint64_t x = rng;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    rng = x;
    return x;
}

/* 头条夹具：恰好 2000 字符、300 词。201 个词长 6、99 个词长 5，
 * 词字节 201*6+99*5 = 1701，299 个单空格 -> 1701+299 = 2000。 */
static char *make_headline(size_t *n_out) {
    size_t W = 300;
    char *s = malloc(2000 + 64);
    size_t p = 0;
    for (size_t i = 0; i < W; i++) {
        size_t L = (i < 201) ? 6 : 5;
        for (size_t j = 0; j < L; j++)
            s[p++] = (char)('a' + (unsigned)((i * 3 + j * 5) % 26));
        if (i + 1 < W) s[p++] = ' ';
    }
    s[p] = 0;
    if (p != 2000) { fprintf(stderr, "headline len %zu != 2000\n", p); exit(2); }
    *n_out = p;
    return s;
}

/* 比例夹具：W 个词，长度 5/6 混合（约 2/3 长 6），单空格。n ≈ 6.67W。 */
static char *make_canonical(size_t W, int messy, size_t *n_out) {
    size_t a = (W * 2 + 2) / 3;
    size_t cap = W * 24 + 256;
    char *s = malloc(cap);
    size_t p = 0;
    const char *seps[] = {" ", "  ", "   ", "\t", " \t ", "\n", "\r\n", "\v\f"};
    if (messy) { const char *pre = "  \t\n "; size_t pl = strlen(pre); memcpy(s + p, pre, pl); p += pl; }
    for (size_t i = 0; i < W; i++) {
        size_t L = (i < a) ? 6 : 5;
        for (size_t j = 0; j < L; j++)
            s[p++] = (char)('a' + (unsigned)((i * 3 + j * 5 + xr()) % 26));
        if (i + 1 < W) {
            const char *sep = messy ? seps[xr() % 8] : " ";
            size_t sl = strlen(sep);
            memcpy(s + p, sep, sl); p += sl;
        }
    }
    if (messy) { const char *suf = " \n\t  \r "; size_t sl = strlen(suf); memcpy(s + p, suf, sl); p += sl; }
    s[p] = 0;
    *n_out = p;
    return s;
}

/* ---------- 现状慢核：lab3 p3_reverse_words 风格（每词 malloc，不设 256 上限） ---------- */
static size_t slow_reverse_words(char *s) {
    size_t n = strlen(s);
    char **tok = malloc(sizeof(char *) * (n / 2 + 2));
    size_t nt = 0, i = 0;
    while (i < n) {
        while (i < n && is_ws((unsigned char)s[i])) i++;
        if (i >= n) break;
        size_t st = i;
        while (i < n && !is_ws((unsigned char)s[i])) i++;
        size_t l = i - st;
        char *p = malloc(l + 1);
        memcpy(p, s + st, l); p[l] = 0;
        tok[nt++] = p;
    }
    size_t k = 0;
    for (size_t t = nt; t-- > 0;) {
        size_t l = strlen(tok[t]);
        memcpy(s + k, tok[t], l); k += l;
        if (t) s[k++] = ' ';
        free(tok[t]);
    }
    s[k] = 0;
    free(tok);
    return k;
}

/* ---------- 计时工具 ---------- */
static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* 直接调 p4_reverse_words：rounds 轮、每轮 iters 次，返回 best/med（ns/次）。 */
static void bench_p4(const char *s, size_t n, int iters, int rounds,
                     double *best, double *med) {
    char *out = malloc(n + 64);
    volatile size_t sink = 0;
    for (int r = 0; r < 200; r++) sink += p4_reverse_words(s, n, out, n + 1);
    double samples[64];
    for (int r = 0; r < rounds; r++) {
        double t0 = now_ns();
        size_t acc = 0;
        for (int k = 0; k < iters; k++) acc += p4_reverse_words(s, n, out, n + 1);
        samples[r] = (now_ns() - t0) / (double)iters;
        sink += acc;
    }
    qsort(samples, (size_t)rounds, sizeof(double), cmp_double);
    *best = samples[0];
    *med = samples[rounds / 2];
    free(out);
    (void)sink;
}

/* 原地版：每次从 base 恢复 work 再跑。 */
static void bench_inplace(const char *base, size_t n, int iters, int rounds,
                          double *best, double *med) {
    char *work = malloc(n + 64);
    volatile size_t sink = 0;
    for (int r = 0; r < 50; r++) { memcpy(work, base, n); sink += p4_reverse_words_inplace(work, n); }
    double samples[64];
    for (int r = 0; r < rounds; r++) {
        double t0 = now_ns();
        size_t acc = 0;
        for (int k = 0; k < iters; k++) {
            memcpy(work, base, n);
            acc += p4_reverse_words_inplace(work, n);
        }
        samples[r] = (now_ns() - t0) / (double)iters;
        sink += acc;
    }
    qsort(samples, (size_t)rounds, sizeof(double), cmp_double);
    *best = samples[0];
    *med = samples[rounds / 2];
    free(work);
    (void)sink;
}

/* 慢核：同样含恢复拷贝。 */
static void bench_slow(const char *base, size_t n, int iters, int rounds,
                       double *best, double *med) {
    char *work = malloc(n + 64);
    work[n] = '\0';
    volatile size_t sink = 0;
    for (int r = 0; r < 10; r++) { memcpy(work, base, n); work[n] = '\0'; sink += slow_reverse_words(work); }
    double samples[64];
    for (int r = 0; r < rounds; r++) {
        double t0 = now_ns();
        size_t acc = 0;
        for (int k = 0; k < iters; k++) {
            memcpy(work, base, n);
            work[n] = '\0';
            acc += slow_reverse_words(work);
        }
        samples[r] = (now_ns() - t0) / (double)iters;
        sink += acc;
    }
    qsort(samples, (size_t)rounds, sizeof(double), cmp_double);
    *best = samples[0];
    *med = samples[rounds / 2];
    free(work);
    (void)sink;
}

struct case_def {
    const char *name;
    size_t W;
    int messy;
    int iters;
    int slow_iters;
    int do_slow;
    int exact_headline;
};

int main(void) {
    setbuf(stdout, NULL);
    printf("perf4 C bench  tier=%s\n", p4_impl_tier());
    long rss_kb = 0;
    FILE *rf = fopen("/proc/self/status", "r");
    if (rf) {
        char line[256];
        while (fgets(line, sizeof line, rf))
            if (!strncmp(line, "VmHWM:", 6)) { rss_kb = atol(line + 6); break; }
        fclose(rf);
    }
    printf("process VmHWM ~= %ld KiB (含解释器/库基线)\n\n", rss_kb);

    struct case_def defs[] = {
        {"headline_2000_300", 300, 0, 200000, 2000, 1, 1},
        {"messy_2000_300",    300, 1, 100000, 1000, 1, 0},
        {"small_199_30",       30,  0, 500000, 5000, 1, 0},
        {"scale_200k_30k",     30000, 0, 5000, 200, 1, 0},
        {"scale_200k_30k_m",  30000, 1, 5000, 200, 1, 0},
        {"big_1m_150k",       150000, 0, 800, 20, 1, 0},
        {"big_1m_150k_m",     150000, 1, 800, 20, 1, 0},
        {"big_1m_15k",        15000, 0, 3000, 200, 1, 0},
    };
    int nd = (int)(sizeof defs / sizeof defs[0]);

    printf("%-22s %8s %8s | %12s %12s | %12s | %10s\n",
           "case", "n", "words", "p4 best(ns)", "p4 med(ns)", "inplace best", "slow best");
    printf("%.108s\n", "------------------------------------------------------------------------------------------------------------");

    printf("JSON_BEGIN\n");
    printf("{\"tier\":\"%s\",\"rss_hwm_kb\":%ld,\"cases\":[\n", p4_impl_tier(), rss_kb);
    for (int ci = 0; ci < nd; ci++) {
        struct case_def *d = &defs[ci];
        size_t n, nw;
        char *s = d->exact_headline ? make_headline(&n) : make_canonical(d->W, d->messy, &n);
        /* 词数用参考统计 */
        nw = 0; { size_t i = 0; int inw = 0;
            while (i < n) { if (is_ws((unsigned char)s[i])) { if (inw) { nw++; inw = 0; } } else inw = 1; i++; }
            if (inw) nw++; }

        /* 正确性自检：p4 与慢核（在副本上）结果一致（慢核也是合法参考）。 */
        {
            char *ref = malloc(n + 64);
            size_t rl = p4_reverse_words(s, n, ref, n + 1);
            char *wk = malloc(n + 64);
            memcpy(wk, s, n);
            wk[n] = '\0';
            size_t sl = slow_reverse_words(wk);
            if (rl != sl || memcmp(ref, wk, rl) != 0 || ref[rl] != 0) {
                printf("CORRECTNESS MISMATCH in %s: p4=%zu slow=%zu\n", d->name, rl, sl);
                return 1;
            }
            free(ref); free(wk);
        }

        double pb, pm, ib, im, sb = 0, sm = 0;
        bench_p4(s, n, d->iters, 11, &pb, &pm);
        bench_inplace(s, n, d->iters / 4 < 200 ? 200 : d->iters / 4, 7, &ib, &im);
        if (d->do_slow) bench_slow(s, n, d->slow_iters, 7, &sb, &sm);

        printf("%-22s %8zu %8zu | %12.1f %12.1f | %12.1f | %10.1f",
               d->name, n, nw, pb, pm, ib, sb);
        if (d->do_slow) printf(" | speedup %.1fx", sb / pb);
        printf("\n");

        printf("  {\"name\":\"%s\",\"n\":%zu,\"words\":%zu,"
               "\"p4_best_ns\":%.1f,\"p4_med_ns\":%.1f,"
               "\"inplace_best_ns\":%.1f,\"slow_best_ns\":%.1f,\"speedup_vs_slow\":%.2f}%s\n",
               d->name, n, nw, pb, pm, ib, sb,
               d->do_slow ? sb / pb : 0.0, ci + 1 < nd ? "," : "");
        fflush(stdout);
        free(s);
    }
    printf("]}\n");
    printf("JSON_END\n");
    printf("\n阈值对照（本机实测 best）：2000 字符/300 词 p4 目标 <=300 ns；"
           "1,000,000 字符 p4 目标 <=200000 ns；相对慢核 >=20x。\n");
    return 0;
}
