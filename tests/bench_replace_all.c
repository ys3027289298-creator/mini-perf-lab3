/*
 * bench_replace_all.c —— p3_replace_all 的纯 C 微基准。
 *
 * 剥离 ctypes/Python 封送，量内核裸耗时。任务书性能口径：
 *   单次替换 <= 9 us；一千万字符 <= 900 ms。
 * 预算只对普通 -O2 构建（build/plain）成立；MODE=asan 下有插桩开销，
 * 耗时会超预算，属预期，ASan 构建只用于 tests 的内存/UB 正确性。
 *
 * 两类负载：
 *   A. 小串（含三处命中）反复换：等长、变长、换空三种，环形缓冲
 *      4096 槽，每轮 100 万次，七轮取 min（能力上界）与 median（稳态），
 *      判定单次 <= 9 us；
 *   B. 一千万字符大串整体换一次：变长（X->"ab"，结果约 1140 万字符）
 *      与换空（X->""，结果约 857 万字符）各七轮取 min，
 *      判定 <= 900 ms。
 * 输出行以 "REPLBENCH" 开头，便于 bench_replace_accept.py 解析。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "perf3.h"

#define RING 4096
#define SMALL_ITERS 1000000L
#define ROUNDS 7
#define BIG_N 10000000UL
#define NS_PER_CALL_BUDGET 9000.0   /* 9 us */
#define BIG_MS_BUDGET 900.0

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

static volatile size_t g_sink = 0;   /* 防优化的汇聚点 */

/* 小串：每轮重放种子，保证输入分布一致；缓冲按最坏结果放大。 */
static double run_small(const char *seed, const char *from, const char *to,
                        double *median_out) {
    static char ring[RING][64];
    size_t n = strlen(seed);
    for (int i = 0; i < RING; i++) memcpy(ring[i], seed, n + 1);

    double samples[ROUNDS];
    size_t sink = 0;
    for (int r = 0; r < ROUNDS; r++) {
        for (int i = 0; i < RING; i++) memcpy(ring[i], seed, n + 1);
        double t0 = now_sec();
        for (long i = 0; i < SMALL_ITERS; i++)
            sink += p3_replace_all(ring[(size_t)i & (RING - 1)], 64, from, to);
        double t1 = now_sec();
        samples[r] = (t1 - t0) * 1e9 / (double)SMALL_ITERS;
    }
    double sorted[ROUNDS];
    memcpy(sorted, samples, sizeof samples);
    qsort(sorted, ROUNDS, sizeof(double), cmp_double);
    *median_out = sorted[ROUNDS / 2];
    g_sink += sink;
    return sorted[0];
}

/* 大串：每轮重建原文再换，量单次整体替换。 */
static double run_big(const char *from, const char *to, size_t *out_len) {
    static char *big = NULL;
    size_t cap = BIG_N * 2 + 64;
    if (!big) big = (char *)malloc(cap);
    if (!big) { fprintf(stderr, "oom\n"); exit(2); }

    double best = 1e30;
    for (int r = 0; r < ROUNDS; r++) {
        for (size_t i = 0; i < BIG_N; i++) big[i] = (i % 7 == 0) ? 'X' : 'a';
        big[BIG_N] = 0;
        double t0 = now_sec();
        size_t k = p3_replace_all(big, cap, from, to);
        double t1 = now_sec();
        if (t1 - t0 < best) { best = t1 - t0; *out_len = k; }
        g_sink += k;
    }
    return best;
}

int main(void) {
    setbuf(stdout, NULL);
    int bad = 0;

    struct { const char *seed, *from, *to, *tag; } cases[] = {
        {"aXbXcX", "X", "Y",   "small 3-hit equal (三处命中等长)"},
        {"aXbXcX", "X", "YZ",  "small 3-hit grow  (三处命中变长)"},
        {"aXbXcX", "X", "",    "small 3-hit empty (三处命中换空)"},
        {"aXbXcX", "X", "XYZ", "small 3-hit grow3 (三处命中长三倍)"},
    };
    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        double median_ns;
        double min_ns = run_small(cases[c].seed, cases[c].from, cases[c].to,
                                  &median_ns);
        int pass = min_ns <= NS_PER_CALL_BUDGET;
        if (!pass) bad++;
        printf("REPLBENCH %-34s min=%8.3f ns  median=%8.3f ns  "
               "budget 9us  %s\n",
               cases[c].tag, min_ns, median_ns, pass ? "PASS" : "FAIL");
    }

    struct { const char *from, *to, *tag; } bigs[] = {
        {"X", "ab", "10M chars grow (X->ab)"},
        {"X", "",   "10M chars empty (X->\"\")"},
        {"X", "Y",  "10M chars equal (X->Y)"},
    };
    for (size_t c = 0; c < sizeof bigs / sizeof bigs[0]; c++) {
        size_t out_len = 0;
        double best_s = run_big(bigs[c].from, bigs[c].to, &out_len);
        double ms = best_s * 1e3;
        int pass = ms <= BIG_MS_BUDGET;
        if (!pass) bad++;
        printf("REPLBENCH %-28s min=%8.2f ms  out_len=%zu  "
               "budget 900ms  %s\n",
               bigs[c].tag, ms, out_len, pass ? "PASS" : "FAIL");
    }

    printf("REPLBENCH summary: %s\n", bad ? "FAIL" : "ALL PASS");
    return bad ? 1 : 0;
}
