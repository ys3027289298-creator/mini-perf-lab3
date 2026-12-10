/*
 * bench_upper_c.c —— 大写内核 C 侧 A/B 微基准。
 *
 * 新 p3_upper 分派内核 vs tests/upper_legacy.c 的任务前逐字循环，
 * 同机同进程同语料；每个样本在一个计时窗口内重复 B 次转换
 * （转换幂等：已大写的缓冲再跑一遍，比较/查表/写回的工作量不变），
 * 窗口耗时除以 B 得到单次成本，再取 31 个样本的最小值。
 * 这种口径把 clock_gettime 的单次调用开销摊薄，适合 1200 字符
 * 这种百纳秒级内核的比率对照。
 *
 * 构建：make bench-upper-c；用法：./build/plain/bench_upper_c
 */
#define _POSIX_C_SOURCE 200809L
#include "p3_upper.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

extern void p3_upper_legacy_inplace(char *s, size_t n);

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void fill_mixed(char *buf, size_t n, unsigned seed) {
    unsigned st = seed ? seed : 1u;
    for (size_t i = 0; i < n; i++) {
        st = st * 1103515245u + 12345u;
        unsigned r = (st >> 16) & 255u;
        if (r < 102) buf[i] = (char)('a' + (int)(r % 26));
        else if (r < 150) buf[i] = (char)('A' + (int)(r % 26));
        else buf[i] = (char)("0123456789 ,.-_/:"[r % 17]);
    }
    buf[n] = '\0';
}

typedef void (*fn_t)(char *, size_t);

/* 返回每次调用的最佳纳秒数（31 窗取 min，窗内 B 次）。 */
static double bench_batched(fn_t fn, char *work, size_t n, int B) {
    for (int w = 0; w < 20; w++) fn(work, n);
    double best = 1e18;
    for (int s = 0; s < 31; s++) {
        uint64_t t0 = now_ns();
        for (int b = 0; b < B; b++) fn(work, n);
        uint64_t dt = now_ns() - t0;
        double per = (double)dt / (double)B;
        if (per < best) best = per;
    }
    return best;
}

static int batch_for(size_t n) {
    if (n <= 1200) return 20000;
    if (n <= 10000) return 5000;
    if (n <= 100000) return 500;
    return 50;
}

int main(void) {
    setbuf(stdout, NULL);
    size_t sizes[] = {1000, 1200, 2000, 5000, 10000, 20000, 24000, 50000,
                      100000, 200000, 500000, 750000, 1000000};
    size_t ns = sizeof sizes / sizeof sizes[0];
    p3_upper_set_core("auto");
    printf("kernel=%s  (batched min-of-31, idempotent repeats)\n", p3_upper_core());
    printf("%8s | %12s %9s %8s | %12s %9s | %8s\n",
           "n", "new ns/call", "ns/ch", "GB/s",
           "legacy ns", "ns/ch", "ratio");
    int ok = 1;
    for (size_t i = 0; i < ns; i++) {
        size_t n = sizes[i];
        int B = batch_for(n);
        char *base = (char *)malloc(n + 1);
        char *nw = (char *)malloc(n + 1);
        char *lw = (char *)malloc(n + 1);
        if (!base || !nw || !lw) { fprintf(stderr, "oom\n"); return 2; }
        fill_mixed(base, n, 20261211u + (unsigned)n);
        memcpy(nw, base, n + 1);
        memcpy(lw, base, n + 1);

        double nn = bench_batched(p3_upper_inplace, nw, n, B);
        double ln = bench_batched(p3_upper_legacy_inplace, lw, n, B);

        /* 正确性留痕：单次新内核结果必须等于逐字节规则 */
        memcpy(nw, base, n + 1);
        p3_upper_inplace(nw, n);
        int correct = 1;
        for (size_t j = 0; j < n; j++)
            if ((unsigned char)nw[j] != p3_upper_byte((unsigned char)base[j])) {
                correct = 0; break;
            }
        if (!correct) ok = 0;

        printf("%8zu | %12.1f %9.4f %8.2f | %12.1f %9.4f | %7.2fx %s\n",
               n, nn, nn / (double)n, (double)n / (nn * 1e-9) / 1e9,
               ln, ln / (double)n, ln / nn, correct ? "" : "MISMATCH");
        free(base); free(nw); free(lw);
    }
    printf("\nA/B bench done; correctness=%s\n", ok ? "PASS" : "FAIL");
    return ok ? 0 : 1;
}
