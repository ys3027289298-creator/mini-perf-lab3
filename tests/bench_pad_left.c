/*
 * bench_pad_left.c —— p3_pad_left 的纯 C 微基准。
 *
 * 剥离 ctypes/Python 封送，量内核裸耗时。任务书性能口径：
 *   单次补零 <= 7 ns；一千万次 <= 75 ms。
 * 预算只对普通 -O2 构建（build/plain）成立；MODE=asan 下有插桩开销，
 * 耗时会超预算，属预期，ASan 构建只用于 tests 的内存/UB 正确性。
 * 做法：环形缓冲（4096 个槽位）预放好输入串，每轮 1000 万次调用，
 * 七轮报告 min（能力上界）与 median（稳态），并直接打印是否过线。
 * 输出行以 "PADBENCH" 开头，便于 bench_pad_accept.py 解析。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "perf3.h"

#define RING 4096
#define ITERS 10000000L
#define ROUNDS 7
#define NS_PER_CALL_BUDGET 7.0
#define TOTAL_MS_BUDGET 75.0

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

static double run_case(const char *seed, size_t width, char fill,
                       double *per_call_out, long iters) {
    static char ring[RING][24];
    size_t n = strlen(seed);
    for (int i = 0; i < RING; i++) memcpy(ring[i], seed, n + 1);

    double samples[ROUNDS];
    size_t sink = 0;
    for (int r = 0; r < ROUNDS; r++) {
        /* 每轮重放种子，保证输入长度分布一致 */
        for (int i = 0; i < RING; i++) memcpy(ring[i], seed, n + 1);
        double t0 = now_sec();
        for (long i = 0; i < iters; i++)
            sink += p3_pad_left(ring[(size_t)i & (RING - 1)], width, fill);
        double t1 = now_sec();
        samples[r] = (t1 - t0) * 1e9 / (double)iters;
    }
    double sorted[ROUNDS];
    memcpy(sorted, samples, sizeof samples);
    qsort(sorted, ROUNDS, sizeof(double), cmp_double);
    *per_call_out = sorted[ROUNDS / 2];           /* median */
    g_sink += sink;                               /* 恒执行，阻止优化 */
    return sorted[0];                             /* min */
}

int main(void) {
    setbuf(stdout, NULL);
    int bad = 0;

    struct { const char *seed; const char *tag; } cases[] = {
        {"123",        "3-digit pad=7 (任务书三位采样)"},
        {"123456789",  "9-digit pad=1 (任务书九位采样)"},
        {"42",         "2-digit pad=8"},
        {"7",          "1-digit pad=9"},
        {"1234567890", "10-digit no-op (够长原样)"},
    };
    for (size_t c = 0; c < sizeof cases / sizeof cases[0]; c++) {
        double median_ns;
        double min_ns = run_case(cases[c].seed, 10, '0', &median_ns, ITERS);
        double total_ms = min_ns * (double)ITERS / 1e6;
        int pass = min_ns <= NS_PER_CALL_BUDGET && total_ms <= TOTAL_MS_BUDGET;
        if (!pass) bad++;
        printf("PADBENCH %-28s min=%6.3f ns  median=%6.3f ns  "
               "10M(min)=%6.2f ms  budget 7ns/75ms  %s\n",
               cases[c].tag, min_ns, median_ns, total_ms,
               pass ? "PASS" : "FAIL");
    }

    printf("PADBENCH summary: %s\n", bad ? "FAIL" : "ALL PASS");
    return bad ? 1 : 0;
}
