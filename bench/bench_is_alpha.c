/* p3_is_alpha 性能基准：C 内核紧循环，报告每调用纳秒的最小值与中位数。
 * 用法：./bench_is_alpha [json_out_path]
 * 只做测量与内置正确性自检；4ns/万字符 的预算是否达成由 JSON 如实记录。 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <stdlib.h>
#include <errno.h>
#include <time.h>
#include "perf3.h"

#define ITERS 20000
#define ROUNDS 9
#define BIG_N 10000

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* 朴素逐字节参考实现（即修复前 isalpha 风格的等价手写循环），仅作基线对照。 */
static int baseline_is_alpha(const char *s) {
    size_t n = strlen(s);
    if (!n) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return 0;
    }
    return 1;
}

typedef int (*alpha_fn)(const char *);

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* 返回中位数（每轮平均每调用 ns 的中位数），*out_min 为最小轮均值。 */
static double measure(alpha_fn fn, const char *s, volatile int *sink, double *out_min) {
    for (int w = 0; w < 2000; w++) *sink += fn(s);
    double samples[ROUNDS];
    for (int r = 0; r < ROUNDS; r++) {
        double t0 = now_ns();
        for (int i = 0; i < ITERS; i++) *sink += fn(s);
        double t1 = now_ns();
        samples[r] = (t1 - t0) / (double)ITERS;
    }
    qsort(samples, ROUNDS, sizeof(double), cmp_double);
    *out_min = samples[0];
    return samples[ROUNDS / 2];
}

struct case_def {
    const char *name;
    const char *data;
    size_t bytes;
    int expect;
    int big_kind; /* 0=普通字面量 1=10k 缓冲（data 指向 g_big） */
};

static char g_big[BIG_N + 1];
static char g_big_bad_digit[BIG_N + 1];
static char g_big_bad_2byte[BIG_N + 1];
static char g_big_mixed[BIG_N + 1];

static void fill_big_all_a(char *buf) {
    memset(buf, 'a', BIG_N);
    buf[BIG_N] = '\0';
}

int main(int argc, char **argv) {
    const char *json_path = argc > 1 ? argv[1] : "artifacts/is_alpha_bench.json";
    setbuf(stdout, NULL);

    fill_big_all_a(g_big);
    memcpy(g_big_bad_digit, g_big, BIG_N + 1);
    g_big_bad_digit[BIG_N / 2] = '1';
    memcpy(g_big_bad_2byte, g_big, BIG_N + 1);
    g_big_bad_2byte[BIG_N - 2] = (char)0xc3;
    g_big_bad_2byte[BIG_N - 1] = (char)0xa9;
    for (size_t i = 0; i < BIG_N; i++) g_big_mixed[i] = (i & 1) ? 'Z' : 'a';
    g_big_mixed[BIG_N] = '\0';

    const char *digit = "abc1def";
    const char *two_byte = "abc\xc3\xa9" "def";
    const char *parens = "abc(def)";
    const char *letters = "abcdefghijklmnopqrstuvwxyz";
    const char *empty = "";

    struct case_def cases[] = {
        {"required-digit",      digit,        strlen(digit),        0, 0},
        {"required-2byte",      two_byte,     strlen(two_byte),     0, 0},
        {"required-parens",     parens,       strlen(parens),       0, 0},
        {"required-letters",    letters,      strlen(letters),      1, 0},
        {"required-empty",      empty,        0,                    0, 0},
        {"10000-all-a",         g_big,        BIG_N,                1, 1},
        {"10000-mixed-case",    g_big_mixed,  BIG_N,                1, 1},
        {"10000-digit-mid",    g_big_bad_digit,   BIG_N,          0, 1},
        {"10000-2byte-tail",    g_big_bad_2byte,   BIG_N,          0, 1},
    };
    enum { NCASES = sizeof(cases) / sizeof(cases[0]) };

    volatile int sink = 0;
    int correctness_fails = 0;
    FILE *jf = fopen(json_path, "w");
    if (!jf) printf("warn: cannot write %s (%s)\n", json_path, strerror(errno));
    if (jf) {
        fprintf(jf, "{\n  \"tool\": \"bench/bench_is_alpha.c\",\n");
        fprintf(jf, "  \"iters_per_round\": %d,\n  \"rounds\": %d,\n", ITERS, ROUNDS);
        fprintf(jf, "  \"budget_ns_for_10000_bytes\": 4,\n  \"cases\": [\n");
    }

    printf("p3_is_alpha C kernel bench  (iters/round=%d rounds=%d)\n", ITERS, ROUNDS);
    printf("%-22s %8s %6s %6s %12s %12s %10s\n",
           "case", "bytes", "expect", "got", "min_ns", "median_ns", "budget4");
    for (int ci = 0; ci < NCASES; ci++) {
        struct case_def *c = &cases[ci];
        int got = p3_is_alpha(c->data);
        if (got != c->expect) {
            correctness_fails++;
            printf("CORRECTNESS FAIL %s: expect %d got %d\n", c->name, c->expect, got);
        }
        double min_new, med_new = measure(p3_is_alpha, c->data, &sink, &min_new);
        double min_base = 0, med_base = 0;
        if (c->bytes >= 1000) {
            med_base = measure(baseline_is_alpha, c->data, &sink, &min_base);
        }
        const char *budget = "-";
        int budget_met = -1;
        if (c->bytes == BIG_N && c->expect == 1) {
            budget_met = (min_new <= 4.0) ? 1 : 0;
            budget = budget_met ? "MET" : "miss";
        }
        printf("%-22s %8zu %6d %6d %12.2f %12.2f %10s",
               c->name, c->bytes, c->expect, got, min_new, med_new, budget);
        if (c->bytes >= 1000)
            printf("   baseline_med=%8.2f ns (speedup %.1fx)", med_base, med_base / med_new);
        printf("\n");
        if (jf) {
            fprintf(jf, "    {\"name\": \"%s\", \"bytes\": %zu, \"expect\": %d, \"got\": %d,",
                    c->name, c->bytes, c->expect, got);
            fprintf(jf, " \"kernel_min_ns\": %.3f, \"kernel_median_ns\": %.3f", min_new, med_new);
            if (c->bytes >= 1000)
                fprintf(jf, ", \"baseline_scalar_median_ns\": %.3f, \"speedup_vs_scalar\": %.2f",
                        med_base, med_base / med_new);
            if (budget_met >= 0)
                fprintf(jf, ", \"budget_ns\": 4, \"budget_met\": %s", budget_met ? "true" : "false");
            fprintf(jf, "}%s\n", ci + 1 < NCASES ? "," : "");
        }
    }
    if (jf) {
        fprintf(jf, "  ]\n}\n");
        fclose(jf);
        printf("wrote %s\n", json_path);
    }
    printf("sink=%d (防优化)\n", sink);
    if (correctness_fails) {
        printf("BENCH CORRECTNESS FAILED: %d\n", correctness_fails);
        return 1;
    }
    printf("bench done: correctness all match\n");
    return 0;
}
