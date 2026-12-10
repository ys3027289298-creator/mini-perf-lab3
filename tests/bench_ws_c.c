/*
 * 空白压缩 C 侧基准：直接调用 p3_ws_compress_n，绕开 Python/ctypes，
 * 给出每个规模的最佳耗时、ns/字符与有效吞吐（GB/s），并附裸拷贝对照。
 *
 * 主表用语料是“真实文本式”的周期块（单词 + 单/多空白与制表/换行），
 * 与 Python 验收的缩放语料同分布，分支行为稳定、逐档线性；
 * 另在 1M 档加测一个 LCG 伪随机语料作为分支预测压力（只报告，不设硬门）。
 *
 * 构建：make bench-ws-c   （或 Makefile 的 build/$(MODE)/bench_ws_c）
 * 用法：./build/plain/bench_ws_c [repeats]
 */
#include "perf3.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* 真实文本式周期块：首尾与内部都含多种 ASCII 空白。 */
static const char BLOCK[] =
    "  the quick brown fox\tjumps over\n"
    "the lazy dog  \r\n"
    "  hello   world\vfoo\fbar\tbaz  ";
static const size_t BLOCK_LEN = sizeof(BLOCK) - 1;

static void make_periodic(char *buf, size_t n) {
    for (size_t i = 0; i < n; i++) buf[i] = BLOCK[i % BLOCK_LEN];
    buf[n] = '\0';
}

/* LCG 伪随机混合语料（分支预测压力用）。 */
static void make_random(char *buf, size_t n, unsigned seed) {
    unsigned state = seed ? seed : 1u;
    static const char ws[] = " \t\n\r\v\f";
    for (size_t i = 0; i < n; i++) {
        state = state * 1103515245u + 12345u;
        unsigned x = (state >> 16) & 0x7fff;
        if (x % 100 < 18) buf[i] = ws[x % 6];
        else buf[i] = (char)('a' + x % 26);
    }
    buf[n] = '\0';
}

static double min_seconds(size_t n, char *in, char *out, int reps,
                         size_t (*fn)(const char *, size_t, char *, size_t)) {
    for (int w = 0; w < 30; w++) fn(in, n, out, n + 1);
    double best = 1e9;
    for (int r = 0; r < reps; r++) {
        double t0 = now_sec();
        size_t k = fn(in, n, out, n + 1);
        double dt = now_sec() - t0;
        (void)k;
        if (dt < best) best = dt;
    }
    return best;
}

/* 对照：同样单趟读 n 写 n 的最简拷贝循环（无空白判定）。 */
static size_t raw_copy(const char *s, size_t n, char *out, size_t cap) {
    (void)cap;
    for (size_t i = 0; i < n; i++) out[i] = s[i];
    out[n] = 0;
    return n;
}

int main(int argc, char **argv) {
    int reps_big = argc > 1 ? atoi(argv[1]) : 200;
    const size_t sizes[] = {1000, 1200, 5000, 10000, 100000, 1000000};
    const size_t nsizes = sizeof(sizes) / sizeof(sizes[0]);

    printf("%10s | %12s %10s %9s | %12s %10s | %6s | %s\n",
           "n", "ws best us", "ns/char", "GB/s", "copy us", "GB/s", "outlen", "gate");
    int all_ok = 1;
    for (size_t si = 0; si < nsizes; si++) {
        size_t n = sizes[si];
        int reps = n <= 1200 ? 5000 : (n <= 10000 ? 1000 : (n <= 100000 ? 200 : reps_big));
        char *in = (char *)malloc(n + 1);
        char *out = (char *)malloc(n + 1);
        if (!in || !out) { fprintf(stderr, "oom\n"); return 2; }
        make_periodic(in, n);

        p3_ws_stats_reset();
        size_t k = p3_ws_compress_n(in, n, out, n + 1);
        unsigned long long calls, ib, ob;
        p3_ws_stats_get(&calls, &ib, &ob);
        if (calls != 1 || ib != (unsigned long long)n || ob != (unsigned long long)k) {
            printf("STATS MISMATCH calls=%llu in=%llu out=%llu k=%zu\n",
                   calls, ib, ob, k);
            all_ok = 0;
        }
        if (k > n || out[k] != '\0') { printf("BAD OUTPUT k=%zu\n", k); all_ok = 0; }

        double ws_best = min_seconds(n, in, out, reps, p3_ws_compress_n);
        double cp_best = min_seconds(n, in, out, reps, raw_copy);
        double ws_us = ws_best * 1e6;
        double ws_ns_per = ws_best * 1e9 / (double)n;
        double ws_gbps = (double)n / ws_best / 1e9;
        double cp_gbps = (double)n / cp_best / 1e9;
        const char *gate = "ok";
        if (n == 1200 && ws_us > 2.0) { gate = "1200>2us FAIL"; all_ok = 0; }
        if (n == 1000000 && ws_us > 1500.0) { gate = "1M>1.5ms FAIL"; all_ok = 0; }
        printf("%10zu | %12.3f %10.3f %9.3f | %12.3f %10.3f | %6zu | %s\n",
               n, ws_us, ws_ns_per, ws_gbps, cp_best * 1e6, cp_gbps, k, gate);
        free(in);
        free(out);
    }

    /* 随机语料压力行（仅 1M，报告分支预测压力下的地板，不参与硬门）。 */
    {
        size_t n = 1000000;
        char *in = (char *)malloc(n + 1);
        char *out = (char *)malloc(n + 1);
        if (in && out) {
            make_random(in, n, 20261211u);
            double b = min_seconds(n, in, out, reps_big, p3_ws_compress_n);
            printf("random-stress %10zu | %12.3f us %10.3f ns/char %9.3f GB/s "
                   "(informational, branch-mispredict bound)\n",
                   n, b * 1e6, b * 1e9 / n, n / b / 1e9);
            free(in);
            free(out);
        }
    }

    printf("\nC bench gates (periodic corpus): %s\n",
           all_ok ? "PASS (1200<=2us, 1M<=1.5ms)" : "FAIL");
    return all_ok ? 0 : 1;
}
