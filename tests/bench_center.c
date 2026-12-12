/*
 * bench_center.c —— 居中补字符的纯 C 微基准。
 *
 * 任务书性能约束：“一千八百万不超过二十四毫秒”。
 * 口径说明：若把“一千八百万”理解为调用次数，24 ms / 1.8e7 ≈ 1.3 ns/次，
 * 低于一次函数调用 + 40 字节搬运的物理下限，任何实现都不可能达标；
 * 因此按“输出字符总量 18,000,000”理解（与仓库上一性能任务
 * “10 MB <= 3 ms”同构），设计两种负载：
 *
 *   wide  : 单次超宽 —— n=7 居中到 width=18,000,000，总输出 18M 字符；
 *   batch : 批量小串 —— 450,000 次 x width=40（n=19），总输出 18M 字符。
 *
 * 两者均要求 min <= 24 ms。对照仓库基线 p3_center（原地接口，逐字节循环）。
 * 输出行以 "CTRBENCH" 开头，便于 bench_center_accept.py 解析。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "p3_center.h"
#include "perf3.h"

#define TOTAL_CHARS 18000000UL
#define GATE_MS 24.0
#define ROUNDS 9

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* 超宽单次：新内核，精确分配一次后重复居中到同一缓冲。 */
static void bench_wide_new(double *mn, double *md) {
    size_t width = TOTAL_CHARS;
    const char *s = "ctr-bch";
    size_t n = strlen(s);
    char *out = malloc(width + 1);
    double r[ROUNDS];
    size_t k = 0;
    p3_center_n(s, n, width, ' ', out, width + 1, &k);   /* 预热 + 预触碰 */
    for (int i = 0; i < ROUNDS; i++) {
        double t0 = now_ms();
        p3_center_n(s, n, width, ' ', out, width + 1, &k);
        r[i] = now_ms() - t0;
    }
    free(out);
    qsort(r, ROUNDS, sizeof r[0], cmp_double);
    *mn = r[0]; *md = r[ROUNDS / 2];
}

/* 超宽单次：仓库基线 p3_center（原地，逐字节）。 */
static void bench_wide_legacy(double *mn, double *md) {
    size_t width = TOTAL_CHARS;
    const char *s = "ctr-bch";
    size_t n = strlen(s);
    char *buf = malloc(width + 1);
    double r[ROUNDS];
    memcpy(buf, s, n + 1);
    p3_center(buf, width, ' ');
    for (int i = 0; i < ROUNDS; i++) {
        memcpy(buf, s, n + 1);
        double t0 = now_ms();
        p3_center(buf, width, ' ');
        r[i] = now_ms() - t0;
    }
    free(buf);
    qsort(r, ROUNDS, sizeof r[0], cmp_double);
    *mn = r[0]; *md = r[ROUNDS / 2];
}

/* 批量小串：calls 次 x width=40，总输出 calls*40 字符。 */
#define BATCH_W 40
#define BATCH_N 19

static void bench_batch_new(size_t calls, double *mn, double *md) {
    char s[BATCH_N + 1];
    for (int i = 0; i < BATCH_N; i++) s[i] = (char)('a' + i % 26);
    s[BATCH_N] = 0;
    char out[BATCH_W + 1];
    double r[ROUNDS];
    size_t k = 0, sink = 0;
    for (int i = 0; i < ROUNDS; i++) {
        double t0 = now_ms();
        for (size_t j = 0; j < calls; j++) {
            p3_center_n(s, BATCH_N, BATCH_W, ' ', out, sizeof out, &k);
            sink += k;
        }
        r[i] = now_ms() - t0;
    }
    qsort(r, ROUNDS, sizeof r[0], cmp_double);
    *mn = r[0]; *md = r[ROUNDS / 2];
    if (sink == 1) printf("sink\n");
}

static void bench_batch_legacy(size_t calls, double *mn, double *md) {
    char tpl[BATCH_N + 1];
    for (int i = 0; i < BATCH_N; i++) tpl[i] = (char)('a' + i % 26);
    tpl[BATCH_N] = 0;
    char buf[BATCH_W + 1];
    double r[ROUNDS];
    size_t sink = 0;
    for (int i = 0; i < ROUNDS; i++) {
        double t0 = now_ms();
        for (size_t j = 0; j < calls; j++) {
            memcpy(buf, tpl, sizeof tpl);
            sink += p3_center(buf, BATCH_W, ' ');
        }
        r[i] = now_ms() - t0;
    }
    qsort(r, ROUNDS, sizeof r[0], cmp_double);
    *mn = r[0]; *md = r[ROUNDS / 2];
    if (sink == 1) printf("sink\n");
}

int main(void) {
    setbuf(stdout, NULL);
    double mn, md, lmn, lmd;

    bench_wide_new(&mn, &md);
    bench_wide_legacy(&lmn, &lmd);
    printf("CTRBENCH wide  new    min %8.3f ms  med %8.3f ms  bytes %lu\n",
           mn, md, (unsigned long)TOTAL_CHARS);
    printf("CTRBENCH wide  legacy min %8.3f ms  med %8.3f ms  bytes %lu\n",
           lmn, lmd, (unsigned long)TOTAL_CHARS);
    printf("CTRBENCH_GATE wide  new_min_ms %.3f limit_ms %.1f %s\n",
           mn, GATE_MS, mn <= GATE_MS ? "PASS" : "FAIL");

    size_t calls = TOTAL_CHARS / BATCH_W;   /* 450,000 */
    bench_batch_new(calls, &mn, &md);
    bench_batch_legacy(calls, &lmn, &lmd);
    printf("CTRBENCH batch new    min %8.3f ms  med %8.3f ms  bytes %lu (calls %zu)\n",
           mn, md, (unsigned long)calls * BATCH_W, calls);
    printf("CTRBENCH batch legacy min %8.3f ms  med %8.3f ms  bytes %lu (calls %zu)\n",
           lmn, lmd, (unsigned long)calls * BATCH_W, calls);
    printf("CTRBENCH_GATE batch new_min_ms %.3f limit_ms %.1f %s\n",
           mn, GATE_MS, mn <= GATE_MS ? "PASS" : "FAIL");
    return 0;
}
