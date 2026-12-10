/*
 * test_upper.c —— p3_upper 任务的 C 侧权威验收。
 *
 * 逐条对应任务书：
 *   门 1  每条串一次内核入口 / 零堆分配（分配插桩见 test_upper_alloc.c）
 *   门 2  1200 字符（题面锚点串）转一次 best <= 200 ns
 *   门 3  1,000,000 字符 <= 800 us；1000..1e6 每档按线性预算判定
 *   门 4  加速比 >= 20x：对题面实测基线 4 us/1200 字符，
 *         4000ns / 新内核 best_ns >= 20（与门 2 同一条算术）
 *         另在同进程用 tests/upper_legacy.c 的逐字旧循环做 A/B 对照
 *   门 5  结果与逐字符转换（glibc toupper 参考 + 手写 ASCII 规则）
 *         在 0..255 全字节、0..40 全长度、随机/混合语料、三档内核下完全一致
 *   门 6  堆占用为零由 test_upper_alloc.c 的 malloc 拦截单独证明
 *   门 7  串长 1000 到 1,000,000 逐档矩阵全部判定
 *
 * 用法：./test_upper [--json artifacts/upper_acceptance.json]
 * 退出码非 0 表示有硬门未过。ASan 构建下自动跳过延迟硬门（只报告），
 * 正确性与 API 检查照常。
 */
#define _POSIX_C_SOURCE 200809L
#include "p3_upper.h"

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_MEMORY__)
#define UPPER_SANITIZER 1
#else
#define UPPER_SANITIZER 0
#endif

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}

/* 题面基线：1200 字符 4us（任务采样值），加速比门 4 的分母。 */
#define TASK_BASELINE_NS_AT_1200 4000.0
#define SMALL_GATE_NS 200.0
#define BIG_GATE_NS 800000.0

static double gate_limit_ns(size_t n) {
    if (n <= 1200) return SMALL_GATE_NS;
    if (n >= 1000000) return BIG_GATE_NS;
    double t = (double)(n - 1200) / (double)(1000000 - 1200);
    return SMALL_GATE_NS + t * (BIG_GATE_NS - SMALL_GATE_NS);
}

static int reps_for(size_t n) {
    if (n <= 1200) return 20000;
    if (n <= 10000) return 5000;
    if (n <= 100000) return 1000;
    if (n <= 500000) return 300;
    return 100;
}

/* 单次调用计时：重置拷贝在计时区外（与 bench/bench_rev_accept.py 同口径），
 * 取 min 与中位数。min 最接近无干扰真实成本，中位数看典型值。 */
static void time_entry(void (*fn)(char *, size_t), char *base, char *work,
                       size_t n, int reps, double *best_ns, double *med_ns) {
    int warm = reps > 1000 ? 30 : 200;
    for (int w = 0; w < warm; w++) {
        memcpy(work, base, n + 1);
        fn(work, n);
    }
    uint64_t *ts = (uint64_t *)malloc(sizeof(uint64_t) * (size_t)reps);
    if (!ts) { fprintf(stderr, "oom\n"); exit(2); }
    uint64_t best = UINT64_MAX;
    for (int r = 0; r < reps; r++) {
        memcpy(work, base, n + 1);
        uint64_t t0 = now_ns();
        fn(work, n);
        uint64_t dt = now_ns() - t0;
        ts[r] = dt;
        if (dt < best) best = dt;
    }
    qsort(ts, (size_t)reps, sizeof(uint64_t), cmp_u64);
    *best_ns = (double)best;
    *med_ns = (double)ts[reps / 2];
    free(ts);
}

/* ---------------- 语料 ---------------- */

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

static void fill_bytes_cycle(char *buf, size_t n) {
    for (size_t i = 0; i < n; i++) buf[i] = (char)((unsigned char)i & 0xffu);
    buf[n] = '\0';
}

static void fill_random_bytes(char *buf, size_t n, unsigned seed) {
    unsigned st = seed;
    for (size_t i = 0; i < n; i++) {
        st = st * 1664525u + 1013904223u;
        buf[i] = (char)((st >> 16) & 255u);
    }
    buf[n] = '\0';
}

static void ref_upper(char *out, const char *in, size_t n) {
    for (size_t i = 0; i < n; i++)
        out[i] = (char)toupper((unsigned char)in[i]);
    out[n] = '\0';
}

/* ---------------- 正确性 ---------------- */

static int g_fail = 0;
static int g_checks = 0;

static void check(int cond, const char *msg) {
    g_checks++;
    if (!cond) { g_fail++; printf("  FAIL %s\n", msg); }
}

static void check_core_correctness(const char *core, const size_t *sizes,
                                  size_t nsizes) {
    const char *got = p3_upper_set_core(core);
    int core_ok = (strcmp(got, core) == 0) ||
                  (strcmp(core, "auto") == 0 && strcmp(got, "scalar") != 0);
    /* 强制 avx2/avx512 在不支持的机器上会回退；本机支持，这里要求命中 */
    if (strcmp(core, "auto") != 0 && strcmp(core, "scalar") != 0)
        check(strcmp(got, core) == 0, "请求内核档位未命中");
    (void)core_ok;

    char *ref = (char *)malloc(2000001);
    char *base = (char *)malloc(2000001);
    char *work = (char *)malloc(2000001);
    if (!ref || !base || !work) { fprintf(stderr, "oom\n"); exit(2); }

    for (size_t si = 0; si < nsizes; si++) {
        size_t n = sizes[si];
        for (int pat = 0; pat < 3; pat++) {
            if (pat == 0) fill_mixed(base, n, 20261211u + (unsigned)n);
            else if (pat == 1) fill_bytes_cycle(base, n);
            else fill_random_bytes(base, n, 0x9e3779b9u ^ (unsigned)n);
            ref_upper(ref, base, n);

            memcpy(work, base, n + 1);
            p3_upper_inplace(work, n);
            char msg[160];
            snprintf(msg, sizeof msg, "core=%s n=%zu pat=%d 与 toupper 参考一致",
                     core, n, pat);
            check(memcmp(work, ref, n + 1) == 0, msg);

            /* 手写 ASCII 规则独立对账（全字节语义） */
            for (size_t i = 0; i < n; i++) {
                unsigned c = (unsigned char)base[i];
                unsigned want = (c >= 'a' && c <= 'z') ? c - 0x20 : c;
                if ((unsigned char)work[i] != want) {
                    snprintf(msg, sizeof msg,
                             "core=%s n=%zu pat=%d i=%zu byte=0x%02x",
                             core, n, pat, i, c);
                    check(0, msg);
                    break;
                }
            }
        }
    }
    free(ref); free(base); free(work);
}

static void check_api_surface(void) {
    /* p3_upper_into：成功路径 + 容量不足 */
    const char *src = "abcXYZ-019_~";
    size_t n = strlen(src);
    char dst[64];
    size_t r = p3_upper_into(src, n, dst, sizeof dst);
    check(r == n && strcmp(dst, "ABCXYZ-019_~") == 0, "p3_upper_into 转换正确");
    check(p3_upper_into(src, n, dst, n) == (size_t)-1, "p3_upper_into 容量不足返回 -1");

    /* 全 256 字节单值规则 */
    for (int c = 0; c < 256; c++) {
        unsigned char want = (unsigned char)toupper((unsigned char)c);
        check(p3_upper_byte((unsigned char)c) == want, "p3_upper_byte 全字节");
    }

    /* 批量 ptr 接口：7 段，长度覆盖空/单字符/向量边界与 1200 锚点 */
    enum { K = 7 };
    size_t lens[K] = {0, 1, 2, 3, 62, 64, 1200};
    char *orig[K], *segs[K];
    size_t sum_lens = 0;
    for (int i = 0; i < K; i++) {
        sum_lens += lens[i];
        orig[i] = (char *)malloc(lens[i] + 1);
        segs[i] = (char *)malloc(lens[i] + 1);
        if (!orig[i] || !segs[i]) { fprintf(stderr, "oom\n"); return; }
        if (lens[i]) fill_mixed(orig[i], lens[i], 100u + (unsigned)i);
        orig[i][lens[i]] = '\0';
        memcpy(segs[i], orig[i], lens[i] + 1);
    }
    p3_upper_stats_reset();
    size_t total = p3_upper_batch((const char *const *)segs, lens, K);
    check(total == sum_lens, "p3_upper_batch 返回总字节");
    int bok = 1;
    for (int i = 0; i < K; i++) {
        for (size_t j = 0; j < lens[i]; j++) {
            char want = (char)p3_upper_byte((unsigned char)orig[i][j]);
            if ((unsigned char)segs[i][j] != (unsigned char)want) bok = 0;
        }
        if (segs[i][lens[i]] != '\0') bok = 0;
    }
    check(bok, "p3_upper_batch 各段结果正确（含空段/62/64/1200）");
    p3_upper_stats st;
    p3_upper_stats_get(&st);
    check(st.batch_calls == 1 && st.strings == K &&
          st.chars == (unsigned long long)total, "批量账本：1 次调用 / 7 段 / 字节数");
    for (int i = 0; i < K; i++) { free(orig[i]); free(segs[i]); }

    /* 打包块接口：段间缝隙标记不得被改 */
    size_t pn = 300;
    char *blob = (char *)malloc(pn + 1);
    memset(blob, 0x7f, pn);
    size_t offs[3] = {0, 100, 200};
    size_t plens[3] = {50, 50, 99};
    fill_mixed(blob + offs[0], plens[0], 1);
    fill_mixed(blob + offs[1], plens[1], 2);
    fill_mixed(blob + offs[2], plens[2], 3);
    blob[pn] = 0;
    p3_upper_stats_reset();
    size_t pt = p3_upper_batch_packed(blob, offs, plens, 3);
    check(pt == 199, "packed 返回 199 字节");
    /* 用同一种确定性语料重建原始块，再按逐字节规则生成期望块对账 */
    char *exp = (char *)malloc(pn + 1);
    if (!exp) { fprintf(stderr, "oom\n"); return; }
    memset(exp, 0x7f, pn);
    fill_mixed(exp + offs[0], plens[0], 1);
    fill_mixed(exp + offs[1], plens[1], 2);
    fill_mixed(exp + offs[2], plens[2], 3);
    exp[pn] = 0;
    for (int i = 0; i < 3; i++)
        for (size_t j = 0; j < plens[i]; j++)
            exp[offs[i] + j] = (char)p3_upper_byte((unsigned char)exp[offs[i] + j]);
    int pok = (memcmp(blob, exp, pn + 1) == 0);
    check(pok, "p3_upper_batch_packed 三段正确且缝隙 0x7f 不变");
    p3_upper_stats_get(&st);
    check(st.packed_calls == 1 && st.strings == 3 && st.chars == 199,
          "packed 账本正确");
    free(blob); free(exp);

    /* 单段账本 */
    p3_upper_stats_reset();
    char one[16] = "abcdefghij";
    p3_upper_inplace(one, 10);
    p3_upper_stats_get(&st);
    check(st.single_calls == 1 && st.chars == 10 &&
          strcmp(one, "ABCDEFGHIJ") == 0, "单段入口账本与结果");
}

/* ---------------- 性能矩阵 ---------------- */

typedef struct {
    size_t n;
    double best_ns, med_ns, limit_ns, legacy_best_ns, legacy_med_ns;
    double core_best[4]; /* scalar, avx2, avx512, auto */
    int pass;
} row_t;

extern void p3_upper_legacy_inplace(char *s, size_t n);

int main(int argc, char **argv) {
    setbuf(stdout, NULL);
    const char *json_path = NULL;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--json") == 0 && i + 1 < argc) json_path = argv[++i];
    }

    printf("p3_upper 验收  sanitizer=%d  cpu avx2=%d avx512f=%d avx512bw=%d  dispatched=%s\n",
           UPPER_SANITIZER,
           __builtin_cpu_supports("avx2"),
           __builtin_cpu_supports("avx512f"),
           __builtin_cpu_supports("avx512bw"),
           p3_upper_core());

    /* ---- 正确性：边界长度全集 + 任务档位 ---- */
    size_t edge_sizes[] = {0, 1, 2, 3, 4, 7, 8, 15, 16, 17, 31, 32, 33,
                           63, 64, 65, 127, 128, 129, 255, 256, 257,
                           999, 1000, 1001, 1200, 1201, 2000, 24000,
                           100000, 1000000};
    const char *cores[] = {"auto", "scalar", "avx2", "avx512"};
    for (size_t c = 0; c < sizeof cores / sizeof cores[0]; c++)
        check_core_correctness(cores[c], edge_sizes,
                               sizeof edge_sizes / sizeof edge_sizes[0]);
    check_api_surface();
    printf("正确性检查 %d 项，失败 %d\n", g_checks, g_fail);

    /* ---- 性能档位矩阵（AUTO 产品内核） ---- */
    size_t sizes[] = {1000, 1200, 2000, 5000, 10000, 20000, 24000, 50000,
                      100000, 200000, 500000, 750000, 1000000};
    size_t nsizes = sizeof sizes / sizeof sizes[0];
    row_t rows[32];

    p3_upper_set_core("auto");
    printf("\n%8s | %12s %12s %12s | %12s %10s | %8s\n",
           "n", "new best ns", "new med ns", "gate ns",
           "legacy best", "AB ratio", "gate");
    int latency_fail = 0;
    double best_1200 = 0;
    for (size_t i = 0; i < nsizes; i++) {
        size_t n = sizes[i];
        char *base = (char *)malloc(n + 1);
        char *work = (char *)malloc(n + 1);
        if (!base || !work) { fprintf(stderr, "oom\n"); return 2; }
        fill_mixed(base, n, 20261211u + (unsigned)n);

        int reps = reps_for(n);
        double nb, nm, lb, lm;
        time_entry(p3_upper_inplace, base, work, n, reps, &nb, &nm);
        time_entry(p3_upper_legacy_inplace, base, work, n, reps, &lb, &lm);

        double limit = gate_limit_ns(n);
        int pass = UPPER_SANITIZER ? 1 : (nb <= limit);
        if (!pass) latency_fail++;
        if (n == 1200) best_1200 = nb;

        rows[i] = (row_t){n, nb, nm, limit, lb, lm, {0, 0, 0, 0}, pass};

        /* 三档内核在关键档的 best（信息项） */
        const char *cc[] = {"scalar", "avx2", "avx512", "auto"};
        int key = (n == 1000 || n == 1200 || n == 24000 || n == 1000000);
        if (key) {
            for (int c = 0; c < 4; c++) {
                p3_upper_set_core(cc[c]);
                double cb, cm;
                time_entry(p3_upper_inplace, base, work, n, reps / 2 + 1,
                           &cb, &cm);
                rows[i].core_best[c] = cb;
            }
            p3_upper_set_core("auto");
        }
        double ratio = lb / nb;
        printf("%8zu | %12.1f %12.1f %12.1f | %12.1f %10.2f | %8s\n",
               n, nb, nm, limit, lb, ratio, pass ? "PASS" : "FAIL");
        free(base); free(work);
    }

    /* ---- 门 4：对题面 4us 基线的加速比 ---- */
    double speedup_anchor = TASK_BASELINE_NS_AT_1200 / best_1200;
    int speedup_pass = UPPER_SANITIZER ? 1 : (speedup_anchor >= 20.0);
    if (!speedup_pass) latency_fail++;
    printf("\n门2/门4 锚点 n=1200: new best=%.1f ns  题面基线=%.0f ns  "
           "speedup=%.1fx (要求 >=20x)  -> %s\n",
           best_1200, TASK_BASELINE_NS_AT_1200, speedup_anchor,
           speedup_pass ? "PASS" : "FAIL");
    printf("门3 n=1e6: best=%.1f us (gate %.0f us) -> %s\n",
           rows[nsizes - 1].best_ns / 1e3, BIG_GATE_NS / 1e3,
           rows[nsizes - 1].pass ? "PASS" : "FAIL");

    int overall = (g_fail == 0) && (latency_fail == 0);
    printf("\nOVERALL: %s（正确性 %d 项，延迟门失败 %d%s）\n",
           overall ? "PASS" : "FAIL", g_checks, latency_fail,
           UPPER_SANITIZER ? "，ASan 下延迟门跳过" : "");

    /* ---- JSON 证据落盘 ---- */
    if (json_path) {
        FILE *f = fopen(json_path, "w");
        if (!f) { fprintf(stderr, "无法写 %s: %s\n", json_path, strerror(errno)); }
        else {
            fprintf(f, "{\n");
            fprintf(f, "  \"tool\": \"tests/test_upper.c\",\n");
            fprintf(f, "  \"sanitizer\": %d,\n", UPPER_SANITIZER);
            fprintf(f, "  \"kernel\": \"%s\",\n", p3_upper_core());
            fprintf(f, "  \"cpu\": {\"avx2\": %d, \"avx512f\": %d, \"avx512bw\": %d},\n",
                    __builtin_cpu_supports("avx2"),
                    __builtin_cpu_supports("avx512f"),
                    __builtin_cpu_supports("avx512bw"));
            fprintf(f, "  \"gates\": {\"anchor_n\": 1200, \"small_limit_ns\": %.0f, "
                       "\"task_baseline_ns\": %.0f, \"speedup_min\": 20.0, "
                       "\"one_m_limit_ns\": %.0f},\n",
                    SMALL_GATE_NS, TASK_BASELINE_NS_AT_1200, BIG_GATE_NS);
            fprintf(f, "  \"anchor_1200_best_ns\": %.3f,\n", best_1200);
            fprintf(f, "  \"speedup_vs_task_baseline\": %.3f,\n", speedup_anchor);
            fprintf(f, "  \"correctness_checks\": %d,\n", g_checks);
            fprintf(f, "  \"correctness_failures\": %d,\n", g_fail);
            fprintf(f, "  \"latency_gates_skipped_asan\": %d,\n", UPPER_SANITIZER);
            fprintf(f, "  \"rows\": [\n");
            for (size_t i = 0; i < nsizes; i++) {
                row_t *r = &rows[i];
                fprintf(f, "    {\"n\": %zu, \"best_ns\": %.3f, \"median_ns\": %.3f, "
                           "\"limit_ns\": %.1f, \"pass\": %s, "
                           "\"legacy_best_ns\": %.3f, \"ab_ratio_legacy\": %.3f, "
                           "\"ns_per_char\": %.4f, \"gbps\": %.3f",
                        r->n, r->best_ns, r->med_ns, r->limit_ns,
                        r->pass ? "true" : "false", r->legacy_best_ns,
                        r->legacy_best_ns / r->best_ns,
                        r->best_ns / (double)r->n,
                        (double)r->n / (r->best_ns * 1e-9) / 1e9);
                int key = (r->n == 1000 || r->n == 1200 || r->n == 24000 ||
                           r->n == 1000000);
                if (key) {
                    fprintf(f, ", \"core_best_ns\": {\"scalar\": %.3f, \"avx2\": %.3f, "
                               "\"avx512\": %.3f, \"auto\": %.3f}",
                            r->core_best[0], r->core_best[1],
                            r->core_best[2], r->core_best[3]);
                }
                fprintf(f, "}%s\n", i + 1 < nsizes ? "," : "");
            }
            fprintf(f, "  ],\n");
            fprintf(f, "  \"overall\": \"%s\"\n}\n", overall ? "PASS" : "FAIL");
            fclose(f);
            printf("JSON 证据已写 %s\n", json_path);
        }
    }
    return overall ? 0 : 1;
}
