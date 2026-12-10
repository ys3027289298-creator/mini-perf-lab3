/*
 * 纯 C 微基准：同一进程内对同一输入跑
 *   - 新实现：p3_b64_encode_bytes（SIMD 内核）
 *   - 旧实现：tests/bench_b64_baseline.c 里 p3_b64_encode_str_old 的逐字副本
 * 输出每档的 min/median 与加速比；bench/bench_b64.py 会解析这些行。
 *
 * 用法：bench_b64 [n]
 * 输出：
 *   CORE_NEW <min µs> <中位数 µs> <GB/s>
 *   CORE_OLD <min µs> <中位数 µs> <GB/s>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "p3_b64.h"

size_t p3_b64_encode_str_old(const char *s, char *out, size_t cap);

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

int main(int argc, char **argv) {
    size_t n = argc > 1 ? strtoul(argv[1], NULL, 10) : 3600;
    /* 输入是 C 字符串：不含 NUL，和旧接口的 strlen 语义一致 */
    char *in = (char *)malloc(n + 64);
    size_t cap = p3_b64_encode_bound(n) + 64;
    char *out = (char *)malloc(cap);
    for (size_t i = 0; i < n; i++) in[i] = (char)('A' + (char)(i % 26));
    in[n] = 0;

    int iters = n <= 4096 ? 4000 : (n <= (1u << 20) ? 200 : 20);
    int samples = iters >= 1000 ? 400 : 40;
    double *s = (double *)malloc(sizeof(double) * (size_t)samples);
    volatile size_t sink = 0;

    /* 新实现 */
    for (int w = 0; w < 20; w++) (void)p3_b64_encode_bytes(in, n, out, cap);
    for (int k = 0; k < samples; k++) {
        double t0 = now_sec();
        for (int i = 0; i < iters; i++) sink += p3_b64_encode_bytes(in, n, out, cap);
        s[k] = (now_sec() - t0) / iters * 1e6;
    }
    qsort(s, (size_t)samples, sizeof(double), cmp_double);
    printf("CORE_NEW %.6f %.6f %.3f\n", s[0], s[samples / 2],
           (double)n / (s[0] * 1e-6) / 1e9);

    /* 旧实现：慢，少跑一些 */
    int old_iters = iters > 200 ? 500 : iters;
    int old_samples = 20;
    for (int w = 0; w < 3; w++) (void)p3_b64_encode_str_old(in, out, cap);
    for (int k = 0; k < old_samples; k++) {
        double t0 = now_sec();
        for (int i = 0; i < old_iters; i++) sink += p3_b64_encode_str_old(in, out, cap);
        s[k] = (now_sec() - t0) / old_iters * 1e6;
    }
    qsort(s, (size_t)old_samples, sizeof(double), cmp_double);
    printf("CORE_OLD %.6f %.6f %.3f\n", s[0], s[old_samples / 2],
           (double)n / (s[0] * 1e-6) / 1e9);

    printf("impl %s\n", p3_b64_impl());
    printf("校验和 %zu\n", (size_t)sink);   /* 防止调用被优化掉 */

    free(s);
    free(out);
    free(in);
    return 0;
}
