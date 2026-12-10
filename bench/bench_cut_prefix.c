/*
 * p3_cut_prefix 微基准（C 层，不含 ctypes 封送）。
 * 对同一条日志缓冲分别跑旧的 O(n) 原地搬移实现和新的零拷贝实现，
 * 并直接按需求里的三条 SLO 判定：
 *   1. 去一次 <= 60 ns
 *   2. 处理一百万字符 <= 30 us
 *   3. 比旧实现快 >= 60x
 * 同时给出 2k -> 200k 串长扫描，证明新实现耗时与整串长度无关。
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "perf3.h"

#define SLO_PER_CALL_NS   60.0
#define SLO_MCHAR_US      30.0
#define SLO_SPEEDUP       60.0

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

/* 真实感日志前缀：时间戳 + 级别，21 字节 */
static const char PREFIX[] = "[2026-12-11T10:00:00Z] ";

static char *make_line(size_t n) {
    size_t p = strlen(PREFIX);
    char *s = malloc(n + 1);
    memcpy(s, PREFIX, p);
    for (size_t i = p; i < n; i++) s[i] = (char)('a' + (i % 26));
    s[n] = 0;
    return s;
}

/* 旧实现：需要可写缓冲，每次先恢复被它改写的前缀 */
static double bench_old(char *work, const char *orig, size_t n, size_t iters) {
    double t0 = now_ns();
    for (size_t k = 0; k < iters; k++) {
        memcpy(work, orig, n + 1);
        p3_strip_prefix(work, PREFIX);
    }
    double total = now_ns() - t0;
    double refill = 0;
    double r0 = now_ns();
    for (size_t k = 0; k < iters; k++) memcpy(work, orig, n + 1);
    refill = now_ns() - r0;
    return (total - refill) / (double)iters;   /* 扣掉恢复缓冲的成本，只留 strip 本身 */
}

/* 新实现：只读、零拷贝，直接计时；用 sink 防止优化掉结果 */
static volatile const char *sink;
static double bench_new(const char *s, size_t iters) {
    double t0 = now_ns();
    for (size_t k = 0; k < iters; k++) sink = p3_cut_prefix(s, PREFIX);
    return (now_ns() - t0) / (double)iters;
}

int main(void) {
    setbuf(stdout, NULL);
    size_t p = strlen(PREFIX);
    int fail = 0;

    /* ---- 1. 串长扫描：2k -> 200k，验证与整串长度无关 ---- */
    printf("== 串长扫描（前缀固定 %zu 字节）==\n", p);
    printf("%9s | %14s | %14s | %8s\n", "len", "old O(n) ns/call", "new O(p) ns/call", "speedup");
    size_t lens[] = {2000, 20000, 200000};
    double new_2k = 0, old_2k = 0;
    for (size_t li = 0; li < 3; li++) {
        size_t n = lens[li];
        char *orig = make_line(n);
        char *work = malloc(n + 1);
        size_t iters = n >= 200000 ? 20000 : (n >= 20000 ? 100000 : 1000000);
        double old_ns = bench_old(work, orig, n, iters);
        double new_ns = bench_new(orig, iters);
        printf("%9zu | %14.1f | %14.1f | %7.1fx\n", n, old_ns, new_ns, old_ns / new_ns);
        if (n == 2000) { new_2k = new_ns; old_2k = old_ns; }
        free(orig); free(work);
    }

    /* ---- 2. 单条延迟 SLO：去一次 <= 60 ns（2k 日志，热缓存）---- */
    {
        size_t n = 2000;
        char *s = make_line(n);
        double ns = bench_new(s, 2000000);
        printf("\n== SLO 1: 单次延迟 ==\n  %.2f ns/call （上限 %.0f ns） -> %s\n",
               ns, SLO_PER_CALL_NS, ns <= SLO_PER_CALL_NS ? "PASS" : "FAIL");
        if (ns > SLO_PER_CALL_NS) fail = 1;
        free(s);
    }

    /* ---- 3. 吞吐 SLO：处理一百万字符 <= 30 us，两种形态都测 ---- */
    {
        printf("\n== SLO 2: 一百万字符吞吐 ==\n");
        /* 形态 A：500 条 2k 日志（入库批处理的真实形态） */
        size_t per = 2000, lines = 500;
        char *arena = malloc(per * lines);
        char *ptrs[500];
        for (size_t i = 0; i < lines; i++) {
            ptrs[i] = make_line(per);
            memcpy(arena + i * per, ptrs[i], per);
            free(ptrs[i]);
            ptrs[i] = arena + i * per;
        }
        size_t rounds = 2000;
        double t0 = now_ns();
        for (size_t r = 0; r < rounds; r++)
            for (size_t i = 0; i < lines; i++) sink = p3_cut_prefix(ptrs[i], PREFIX);
        double us_a = (now_ns() - t0) / 1000.0 / rounds;
        printf("  500 x 2000 字符 = 1e6 字符: %.2f us （上限 %.0f us） -> %s\n",
               us_a, SLO_MCHAR_US, us_a <= SLO_MCHAR_US ? "PASS" : "FAIL");
        if (us_a > SLO_MCHAR_US) fail = 1;
        free(arena);

        /* 形态 B：单条 1M 字符的巨串（只比前缀，与全长无关） */
        size_t big = 1000000;
        char *s = make_line(big);
        size_t iters = 100000;
        t0 = now_ns();
        for (size_t k = 0; k < iters; k++) sink = p3_cut_prefix(s, PREFIX);
        double us_b = (now_ns() - t0) / 1000.0 / iters;
        printf("  单条 1e6 字符巨串        : %.2f us （上限 %.0f us） -> %s\n",
               us_b, SLO_MCHAR_US, us_b <= SLO_MCHAR_US ? "PASS" : "FAIL");
        if (us_b > SLO_MCHAR_US) fail = 1;
        free(s);
    }

    /* ---- 4. 加速比 SLO：同 2k 串，新实现 >= 60x 旧实现 ---- */
    {
        printf("\n== SLO 3: 相对旧实现加速比（2k 串）==\n");
        double speedup = old_2k / new_2k;
        printf("  old %.1f ns -> new %.2f ns = %.1fx （下限 %.0fx） -> %s\n",
               old_2k, new_2k, speedup, SLO_SPEEDUP,
               speedup >= SLO_SPEEDUP ? "PASS" : "FAIL");
        if (speedup < SLO_SPEEDUP) fail = 1;
    }

    printf("\n%s\n", fail ? "SLO 未全部达成" : "全部 SLO 达成");
    return fail;
}
