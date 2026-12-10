/*
 * bench_url_dec.c —— 严格百分号解码的纯 C 微基准。
 *
 * 剥离 ctypes/Python 封送，量内核裸耗时：
 *   - legacy : 仓库基线 p3_url_decode（HEAD 原样，lenient、NUL 串接口）
 *   - strict : 新模块 p3_url_dec_decode（严格语义，AVX-512 分发）
 *   - length : p3_url_dec_length（只校验+计数，精确内存路径的第一遍）
 * 口径：预热 + 输出页预触碰；多轮报告 min（能力上界）与 median（稳态）。
 * 输出行以 "URDBENCH" 开头，便于 bench_url_decode_accept.py 解析。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "p3_url_dec.h"
#include "perf3.h"

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static unsigned rng_state = 20261211u;
static unsigned xr(void) { rng_state = rng_state * 1103515245u + 12345u; return rng_state; }

/* 与任务叙事同构的混合语料：转义词（含中文 UTF-8 百分号串）+ 字面游程。 */
static char *gen_mixed(size_t chars, double escfrac) {
    static const char *esc[] = {"%E4%BD%A0", "%E5%A5%BD", "%20", "%2F", "%41", "%C3%A9"};
    char *s = malloc(chars + 1);
    size_t i = 0;
    while (i < chars) {
        if ((xr() >> 16) % 1000 < (unsigned)(escfrac * 1000)) {
            const char *w = esc[xr() % 6];
            size_t l = strlen(w);
            if (i + l > chars) { s[i++] = 'a'; continue; }
            memcpy(s + i, w, l);
            i += l;
        } else {
            s[i++] = (char)('a' + xr() % 26);
            if (i < chars && (xr() & 1)) s[i++] = ' ';
        }
    }
    s[i] = 0;
    return s;
}

/* 稀疏语料：绝大多数字面，约 2% 的 %20。 */
static char *gen_sparse(size_t chars) {
    char *s = malloc(chars + 1);
    size_t i = 0;
    while (i < chars) {
        if ((xr() & 255) < 20 && i + 3 <= chars) { memcpy(s + i, "%20", 3); i += 3; }
        else s[i++] = (char)('A' + xr() % 26);
    }
    s[i] = 0;
    return s;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

typedef void (*fn_t)(void);

typedef struct {
    const char *in;
    size_t n;
    char *out;
    size_t cap;
    size_t len;
} arg_t;

static void f_legacy(void *p) {
    arg_t *a = p;
    a->len = (size_t)p3_url_decode(a->in, a->out, a->cap);
}
static void f_strict(void *p) {
    arg_t *a = p;
    int r = p3_url_dec_decode(a->in, a->n, a->out, a->cap, &a->len);
    if (r != P3_URD_OK) { printf("URDBENCH fatal strict rc=%d\n", r); exit(2); }
}
static void f_length(void *p) {
    arg_t *a = p;
    a->len = p3_url_dec_length(a->in, a->n);
    if (a->len == (size_t)-1) { printf("URDBENCH fatal length\n"); exit(2); }
}

static double bench_variant(const char *corpus, const char *vname,
                          void (*fn)(void *), arg_t *a, int rounds) {
    /* 预热 */
    for (int w = 0; w < 3; w++) fn(a);
    for (size_t p = 0; p < a->cap; p += 4096) a->out[p] = 0;

    double *ts = malloc((size_t)rounds * sizeof(double));
    for (int r = 0; r < rounds; r++) {
        double t0 = now_sec();
        fn(a);
        ts[r] = now_sec() - t0;
    }
    double best = ts[0];
    for (int r = 1; r < rounds; r++) if (ts[r] < best) best = ts[r];
    double *srt = malloc((size_t)rounds * sizeof(double));
    memcpy(srt, ts, (size_t)rounds * sizeof(double));
    qsort(srt, (size_t)rounds, sizeof(double), cmp_double);
    double med = srt[rounds / 2];
    double gbps_best = a->n / best / 1e9;
    printf("URDBENCH %-14s %-8s n=%-9zu out=%-9zu best_us=%9.3f med_us=%9.3f "
           "best_GBps=%6.2f med_GBps=%6.2f\n",
           corpus, vname, a->n, a->len, best * 1e6, med * 1e6,
           gbps_best, a->n / med / 1e9);
    free(ts); free(srt);
    return best;
}

int main(void) {
    __builtin_cpu_init();
    int has512 = __builtin_cpu_supports("avx512f") &&
                 __builtin_cpu_supports("avx512bw") &&
                 __builtin_cpu_supports("avx512vbmi") &&
                 __builtin_cpu_supports("avx512vbmi2");
    printf("URDBENCH cpu_avx512vbmi2=%d\n", has512);

    struct { const char *name; char *s; size_t n; } corps[] = {
        {"mixed35_6.4M", gen_mixed(6400000, 0.35), 0},
        {"mixed50_6.4M", gen_mixed(6400000, 0.50), 0},
        {"mixed05_6.4M", gen_mixed(6400000, 0.05), 0},
        {"mixed35_10M",   gen_mixed(10000000, 0.35), 0},
        {"sparse_10M",   gen_sparse(10000000), 0},
    };
    int rounds_big = 21;
    for (size_t ci = 0; ci < sizeof(corps) / sizeof(corps[0]); ci++) {
        corps[ci].n = strlen(corps[ci].s);
        size_t n = corps[ci].n;
        char *out = malloc(n + 64);
        arg_t a = {corps[ci].s, n, out, n + 64, 0};

        /* 正确性快查：strict 结果与 legacy 在本语料（合法）上应同长同内容 */
        size_t lold = (size_t)p3_url_decode(a.in, a.out, a.cap);
        size_t lnew = 0;
        int rc = p3_url_dec_decode(a.in, n, out, a.cap, &lnew);
        if (rc != P3_URD_OK || lnew != lold) {
            printf("URDBENCH fatal corpus=%s lold=%zu lnew=%zu rc=%d\n",
                   corps[ci].name, lold, lnew, rc);
            return 2;
        }
        printf("URDBENCH corpus=%s n=%zu legacy_len=%zu strict_len=%zu rc=%d\n",
               corps[ci].name, n, lold, lnew, rc);

        double b_leg = bench_variant(corps[ci].name, "legacy",
                                     (void (*)(void *))f_legacy, &a, rounds_big);
        double b_new = bench_variant(corps[ci].name, "strict",
                                     (void (*)(void *))f_strict, &a, rounds_big);
        double b_len = bench_variant(corps[ci].name, "length",
                                     (void (*)(void *))f_length, &a, rounds_big);
        printf("URDBENCH_RATIO corpus=%s legacy_min_us=%.3f strict_min_us=%.3f "
               "length_min_us=%.3f speedup_c=%.2f\n",
               corps[ci].name, b_leg * 1e6, b_new * 1e6, b_len * 1e6, b_leg / b_new);
        free(out);
        free(corps[ci].s);
    }

    /* 小串单次延迟（内核口径，best of 200k） */
    const char *small[] = {
        "%41", "hello", "%E4%BD%A0", "a%20b%20c%20d",
        "https://example.com/p?q=1&x=%2F%41", "%41%42%43%44%45%46", NULL};
    printf("URDBENCH small_latency_best_of_200k\n");
    for (int i = 0; small[i]; i++) {
        size_t n = strlen(small[i]);
        char out[256]; size_t k = 0;
        double best = 1e9;
        for (int r = 0; r < 200000; r++) {
            double t0 = now_sec();
            int rc = p3_url_dec_decode(small[i], n, out, sizeof out, &k);
            double d = now_sec() - t0;
            if (d < best) best = d;
            (void)rc;
        }
        printf("URDBENCH small n=%2zu out=%2zu best_ns=%8.1f  %s\n",
               n, k, best * 1e9, small[i]);
    }
    printf("URDBENCH DONE\n");
    return 0;
}
