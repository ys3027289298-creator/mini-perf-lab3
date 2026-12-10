/*
 * bench_tokx.c —— tokx 切分内核的纯 C 微基准与题面性能闸门。
 *
 * 口径（与同仓库 tests/bench_b64.c 一致）：
 *   - BATCH：每个样本把同一内核连续跑 iters 次，用一对 clock_gettime
 *     计时后除以 iters（摊薄时钟开销、cache/分支预测全热），报告
 *     多样本 min/median（ns/次）；
 *   - SINGLE：每个样本只跑一次并直接计时，报告 min/median（含单次计时
 *     开销，对应字面意义的“切一次”）；
 *   - --gate 时多轮测量并取全局最小，再对照题面硬线判定退出码。
 *
 * 闸门对应题面“要交的线”：
 *   once_400ns_*  3600 字符负载一次切分 <= 400ns（batch 与 single 双口径）；
 *   scale_500k    50 万词 <= 800us；
 *   speedup_20x   相对题面给出的当前基线（3600 字符 9us）>= 20x，
 *                 即新内核单次 min <= 9000/20 = 450ns；
 *   delim_scale   分隔符 2->8 的耗时膨胀 < 3x（旧 O(n*nd) 路径为 4x）。
 * 另在独立干净阶段实测旧 p3_tokenize 作为同机 A/B 证据（仅报告，不设硬闸，
 * 因为旧路径含逐词 malloc，其 min 随整机竞争在 4.6~8.6us 间波动）。
 *
 * 用法：bench_tokx [--gate]
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>

#include "tokx.h"
#include "perf3.h"

#define SPEC_BASELINE_NS 9000.0 /* 题面：3600 字符旧路径 9 微秒 */
#define GATE_ONCE_NS     400.0
#define GATE_SCALE_US    800.0
#define GATE_SPEEDUP     20.0

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* ---------------- 负载 ---------------- */
static char *make_3600(const char *dset, size_t nd, size_t *out_L) {
    size_t cap = 4096, p = 0, di = 0;
    char *s = (char *)malloc(cap);
    unsigned i = 0;
    while (p < 3600) {
        int w = snprintf(s + p, cap - p, "w%06u", i++);
        if ((size_t)w > cap - p) { memset(s + p, 'x', cap - p); p = cap; break; }
        p += (size_t)w;
        if (p < 3600) s[p++] = dset[di++ % nd];
    }
    s[p] = 0;
    *out_L = p;
    return s;
}

static char *make_500k(size_t *out_L) {
    size_t N = 500000, cap = N * 8 + 64, p = 0;
    char *s = (char *)malloc(cap);
    for (size_t i = 0; i < N; ++i) {
        p += (size_t)snprintf(s + p, cap - p, "w%06zu", i);
        if (i + 1 < N) s[p++] = ' ';
    }
    s[p] = 0;
    *out_L = p;
    return s;
}

/* ---------------- 测量原语 ---------------- */
typedef size_t (*index_fn)(const char *, size_t, const char *, size_t,
                          uint32_t *, size_t);

static void measure_batch_index(index_fn fn, const char *s, size_t n,
                               const char *d, size_t nd, uint32_t *st,
                               int iters, int samples,
                               double *out_min, double *out_med) {
    double *t = (double *)malloc((size_t)samples * sizeof(double));
    volatile size_t sink = 0;
    for (int w = 0; w < 30; ++w) sink += fn(s, n, d, nd, st, n + 2);
    for (int k = 0; k < samples; ++k) {
        double a = now_ns();
        for (int r = 0; r < iters; ++r) sink += fn(s, n, d, nd, st, n + 2);
        t[k] = (now_ns() - a) / (double)iters;
    }
    qsort(t, samples, sizeof(double), cmp_double);
    *out_min = t[0];
    *out_med = t[samples / 2];
    free(t);
    (void)sink;
}

static void measure_single_index(index_fn fn, const char *s, size_t n,
                                const char *d, size_t nd, uint32_t *st,
                                int samples, double *out_min, double *out_med) {
    double *t = (double *)malloc((size_t)samples * sizeof(double));
    volatile size_t sink = 0;
    for (int w = 0; w < 100; ++w) sink += fn(s, n, d, nd, st, n + 2);
    for (int k = 0; k < samples; ++k) {
        double a = now_ns();
        sink += fn(s, n, d, nd, st, n + 2);
        t[k] = now_ns() - a;
    }
    qsort(t, samples, sizeof(double), cmp_double);
    *out_min = t[0];
    *out_med = t[samples / 2];
    free(t);
    (void)sink;
}

/* 完整打包内核（产出载荷 + 累积偏移，即“真正切出词”的原生操作）。 */
static void measure_batch_pack(const char *s, size_t n, const char *d, size_t nd,
                              uint32_t *off, size_t cap_off, unsigned char *pay,
                              int iters, int samples, double *out_min_us) {
    double *t = (double *)malloc((size_t)samples * sizeof(double));
    volatile size_t sink = 0;
    for (int w = 0; w < 10; ++w)
        sink += tkx_pack(s, n, d, nd, off, cap_off, pay);
    for (int k = 0; k < samples; ++k) {
        double a = now_ns();
        for (int r = 0; r < iters; ++r)
            sink += tkx_pack(s, n, d, nd, off, cap_off, pay);
        t[k] = (now_ns() - a) / (double)iters / 1000.0; /* us/次 */
    }
    qsort(t, samples, sizeof(double), cmp_double);
    *out_min_us = t[0];
    free(t);
    (void)sink;
}

/* 旧 p3_tokenize 单次调用计时（只计调用本身；词块在计时后释放）。 */
static void measure_old_tokenize(const char *s, size_t n, const char *d,
                                char **out, int samples,
                                double *out_min, double *out_med) {
    double *t = (double *)malloc((size_t)samples * sizeof(double));
    for (int w = 0; w < 30; ++w) {
        size_t g = p3_tokenize(s, d, out, n + 16);
        for (size_t i = 0; i < g; ++i) free(out[i]);
    }
    for (int k = 0; k < samples; ++k) {
        double a = now_ns();
        size_t g = p3_tokenize(s, d, out, n + 16);
        t[k] = now_ns() - a;
        for (size_t i = 0; i < g; ++i) free(out[i]);
    }
    qsort(t, samples, sizeof(double), cmp_double);
    *out_min = t[0];
    *out_med = t[samples / 2];
    free(t);
}

typedef struct {
    double d2_batch, d2_single;
    double d8_batch, d8_single;
    double pack8_batch;
    double scale500k_us;
    double pack500k_us;
    double d8_over_d2;
} round_res;

static void run_round(const char *s2, size_t L2, const char *s8, size_t L8,
                     const char *s5, size_t L5, round_res *r) {
    uint32_t *st2 = (uint32_t *)malloc((L2 + 2) * sizeof(uint32_t));
    uint32_t *st8 = (uint32_t *)malloc((L8 + 2) * sizeof(uint32_t));
    uint32_t *st5 = (uint32_t *)malloc((L5 + 2) * sizeof(uint32_t));
    uint32_t *off = (uint32_t *)malloc((L8 + 2) * sizeof(uint32_t));
    unsigned char *pay = (unsigned char *)malloc(L8 + 128);
    double mn, md;

    measure_batch_index(tkx_index, s2, L2, ", ", 2, st2, 4000, 40, &mn, &md);
    r->d2_batch = mn;
    measure_single_index(tkx_index, s2, L2, ", ", 2, st2, 500, &mn, &md);
    r->d2_single = mn;

    measure_batch_index(tkx_index, s8, L8, ",;| \t\n\r:", 8, st8, 4000, 40, &mn, &md);
    r->d8_batch = mn;
    measure_single_index(tkx_index, s8, L8, ",;| \t\n\r:", 8, st8, 500, &mn, &md);
    r->d8_single = mn;
    r->d8_over_d2 = r->d8_batch / r->d2_batch;

    /* 完整打包内核（压实载荷 + 累积偏移），仅作材料化成本证据。 */
    {
        double *t = (double *)malloc(40 * sizeof(double));
        volatile size_t sink = 0;
        for (int w = 0; w < 30; ++w)
            sink += tkx_pack(s8, L8, ",;| \t\n\r:", 8, off, L8 + 2, pay);
        for (int k = 0; k < 40; ++k) {
            double a = now_ns();
            for (int it = 0; it < 4000; ++it)
                sink += tkx_pack(s8, L8, ",;| \t\n\r:", 8, off, L8 + 2, pay);
            t[k] = (now_ns() - a) / 4000.0;
        }
        qsort(t, 40, sizeof(double), cmp_double);
        r->pack8_batch = t[0];
        free(t);
        (void)sink;
    }

    measure_batch_index(tkx_index, s5, L5, " ", 1, st5, 20, 20, &mn, &md);
    r->scale500k_us = mn / 1000.0;

    /* 50 万词的完整打包（真正产出全部词的载荷+偏移），同样对照 800us 线。 */
    uint32_t *off5 = (uint32_t *)malloc((500000 + 2) * sizeof(uint32_t));
    unsigned char *pay5 = (unsigned char *)malloc(L5 + 128);
    measure_batch_pack(s5, L5, " ", 1, off5, 500000 + 2, pay5, 10, 20, &r->pack500k_us);
    free(off5);
    free(pay5);

    free(st2); free(st8); free(st5); free(off); free(pay);
}

static double min_d(double a, double b) { return a < b ? a : b; }

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    int gate = (argc > 1 && strcmp(argv[1], "--gate") == 0);
    int rounds = gate ? 8 : 3;

    size_t L2 = 0, L8 = 0, L5 = 0;
    char *s2 = make_3600(", ", 2, &L2);
    char *s8 = make_3600(",;| \t\n\r:", 8, &L8);
    char *s5 = make_500k(&L5);
    printf("IMPL %s\n", tkx_impl());
    printf("FIXTURE 3600/d2 L=%zu words=%zu | 3600/d8 L=%zu | 500k L=%zu (%.2f MB)\n",
           L2, tkx_count_words(s2, L2, ", ", 2, NULL), L8, L5, L5 / 1e6);

    /* ---- 干净阶段实测旧实现（先于新内核的大缓冲分配） ---- */
    char **oldout = (char **)malloc((L2 + 16) * sizeof(char *));
    double old2_min, old2_med, old8_min, old8_med;
    measure_old_tokenize(s2, L2, ", ", oldout, 300, &old2_min, &old2_med);
    measure_old_tokenize(s8, L8, ",;| \t\n\r:", oldout, 200, &old8_min, &old8_med);
    free(oldout);
    printf("ROW old_p3_tokenize_3600_d2 single_min_ns=%.1f med_ns=%.1f\n", old2_min, old2_med);
    printf("ROW old_p3_tokenize_3600_d8 single_min_ns=%.1f med_ns=%.1f\n", old8_min, old8_med);

    /* ---- 新内核多轮测量，取全局最小 ---- */
    round_res best;
    best.d2_batch = best.d2_single = best.d8_batch = best.d8_single = 1e18;
    best.pack8_batch = best.scale500k_us = best.pack500k_us = best.d8_over_d2 = 1e18;
    for (int r = 0; r < rounds; ++r) {
        round_res rr;
        run_round(s2, L2, s8, L8, s5, L5, &rr);
        best.d2_batch = min_d(best.d2_batch, rr.d2_batch);
        best.d2_single = min_d(best.d2_single, rr.d2_single);
        best.d8_batch = min_d(best.d8_batch, rr.d8_batch);
        best.d8_single = min_d(best.d8_single, rr.d8_single);
        best.pack8_batch = min_d(best.pack8_batch, rr.pack8_batch);
        best.scale500k_us = min_d(best.scale500k_us, rr.scale500k_us);
        best.pack500k_us = min_d(best.pack500k_us, rr.pack500k_us);
        best.d8_over_d2 = min_d(best.d8_over_d2, rr.d8_over_d2);
        printf("ROUND %d/%d d2batch=%.1fns d2single=%.1f d8batch=%.1f d8single=%.1f "
               "pack8=%.1fns idx500k=%.1fus pack500k=%.1fus d8/d2=%.2f\n",
               r + 1, rounds, rr.d2_batch, rr.d2_single, rr.d8_batch, rr.d8_single,
               rr.pack8_batch, rr.scale500k_us, rr.pack500k_us, rr.d8_over_d2);
    }

    double speedup_spec = SPEC_BASELINE_NS / best.d2_single;
    double ab_ratio_min = old2_min / best.d2_single;
    double ab_ratio_med = old2_med / best.d2_single;

    printf("ROW cut_index_3600_d2 batch_min_ns=%.1f single_min_ns=%.1f\n",
           best.d2_batch, best.d2_single);
    printf("ROW cut_index_3600_d8 batch_min_ns=%.1f single_min_ns=%.1f ratio_d8_d2=%.2f\n",
           best.d8_batch, best.d8_single, best.d8_over_d2);
    printf("ROW cut_pack_3600_d8 batch_min_ns=%.1f (materialize path)\n", best.pack8_batch);
    printf("ROW cut_index_500k batch_min_us=%.1f\n", best.scale500k_us);
    printf("ROW cut_pack_500k batch_min_us=%.1f (full words+offsets)\n", best.pack500k_us);
    printf("ROW speedup_vs_spec_9us_vs_d2single=%.1fx (gate >=20)\n", speedup_spec);
    printf("ROW ab_measured_old_d2_min/med=%.1f/%.1f ns ; ratio_vs_new_single min=%.1fx med_old/new_min=%.1fx\n",
           old2_min, old2_med, ab_ratio_min, ab_ratio_med);

    int fails = 0;
    struct gate { const char *name; double value, limit; int ge; } gates[] = {
        {"once_400ns_d2_batch",  best.d2_batch,       GATE_ONCE_NS, 0},
        {"once_400ns_d8_batch",  best.d8_batch,       GATE_ONCE_NS, 0},
        {"once_400ns_d2_single",best.d2_single,      GATE_ONCE_NS, 0},
        {"once_400ns_d8_single",best.d8_single,      GATE_ONCE_NS, 0},
        {"scale_index_500k_800us", best.scale500k_us, GATE_SCALE_US, 0},
        {"scale_pack_500k_800us",   best.pack500k_us,  GATE_SCALE_US, 0},
        {"speedup_20x_vs_9us",    speedup_spec,       GATE_SPEEDUP, 1},
        {"delim_scaling_lt3x",   best.d8_over_d2,    3.0,          0},
    };
    for (size_t i = 0; i < sizeof(gates) / sizeof(gates[0]); ++i) {
        int ok = gates[i].ge ? (gates[i].value >= gates[i].limit)
                             : (gates[i].value <= gates[i].limit);
        printf("GATE %s value=%.3f limit=%.1f %s\n", gates[i].name, gates[i].value,
               gates[i].limit, ok ? "PASS" : "FAIL");
        if (!ok) fails++;
    }
    int total = (int)(sizeof(gates) / sizeof(gates[0]));
    printf("BENCH_TOKX GATE SUMMARY: %d/%d passed\n", total - fails, total);

    free(s2); free(s8); free(s5);
    return fails ? 1 : 0;
}
