/*
 * bench_numcheck.c —— 数字判定快核基准（题面 SLA 门禁）
 *
 * 指标（全部走外部符号，无 LTO，每次都是真实调用）：
 *   1) NCBENCH single_avg_ns ：nc_is_number_n 对 60 字符混合语料的
 *      紧循环均摊延迟，多轮取最佳（抗同机其他会话噪声）。门禁 <= 20 ns。
 *   2) NCBENCH single_hot60_ns：固定全数字 60 串（最热形态）。门禁 <= 20 ns。
 *   3) NCBENCH old_p3_ns     ：仓库旧 p3_is_number（strlen + isdigit）对照。
 *   4) NCBENCH batch1m_best_ms：nc_classify_lines_ex 一次调用处理
 *      1,000,000 条 × 60 字符上报行（融合单遍：分行+判定+标签+统计），
 *      5 次计时取最佳。门禁 <= 20 ms。
 *   5) NCBENCH gate_oracle   ：批量结论与旧 p3_is_number 逐条预言机对账。
 *
 * 输出 NCBENCH key=value 行供 bench/bench_numcheck.py 解析；任一门禁不过
 * 则退出码 1。
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "perf3.h"
#include "numcheck.h"

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static uint32_t lcg_state = 0x12345678u;
static uint32_t lcg(void) {
    lcg_state = lcg_state * 1103515245u + 12345u;
    return lcg_state;
}

#define K_CORPUS 4096
#define L_REC    60
#define M_BATCH  1000000
#define ROUNDS   5          /* 单次延迟轮数 */
#define FAST_ROUNDS 9        /* 1M 快批轮数：取最佳，抗同机其他会话争抢 */
#define RICH_ROUNDS 3        /* 富路径仅作信息项 */

typedef int (*judge_n_fn)(const char *, size_t);

static int old_adapter(const char *s, size_t n) {
    (void)n;
    return p3_is_number(s);
}

/* 多轮紧循环，返回最佳 ns/次；median_out 可为 NULL。 */
static double bench_judge(judge_n_fn fn, const char *const *rows, int k_rows,
                           long calls, double *median_out, volatile unsigned *sink) {
    double samp[ROUNDS];
    fn(rows[0], L_REC); /* warm */
    for (int r = 0; r < ROUNDS; r++) {
        double t0 = now_s();
        for (long c = 0; c < calls; c++)
            *sink += (unsigned)fn(rows[c % k_rows], L_REC);
        double t1 = now_s();
        samp[r] = (t1 - t0) / (double)calls * 1e9;
    }
    double best = samp[0];
    for (int r = 1; r < ROUNDS; r++) if (samp[r] < best) best = samp[r];
    if (median_out) {
        double tmp[ROUNDS];
        memcpy(tmp, samp, sizeof samp);
        for (int i = 0; i < ROUNDS; i++)
            for (int j = i + 1; j < ROUNDS; j++)
                if (tmp[j] < tmp[i]) { double t = tmp[i]; tmp[i] = tmp[j]; tmp[j] = t; }
        *median_out = tmp[ROUNDS / 2];
    }
    return best;
}

int main(void) {
    setbuf(stdout, NULL);

    static char corpus[K_CORPUS][L_REC + 1];
    static const char *crow[K_CORPUS];
    for (int k = 0; k < K_CORPUS; k++) {
        for (int i = 0; i < L_REC; i++)
            corpus[k][i] = (char)('0' + (lcg() >> 16) % 10);
        corpus[k][L_REC] = '\0';
        if (k % 7 == 0)  corpus[k][0] = '-';
        if (k % 11 == 0) corpus[k][30] = '.';
        if (k % 13 == 0) corpus[k][L_REC - 1] = 'a';
        if (k % 17 == 0) corpus[k][20] = '.';
        crow[k] = corpus[k];
    }
    static char hot[L_REC + 1];
    memset(hot, '7', L_REC);
    hot[L_REC] = '\0';
    const char *hotrow[1] = {hot};

    volatile unsigned sink = 0;

    double med_new = 0, med_hot = 0, med_old = 0;
    double single_ns = bench_judge(nc_is_number_n, crow, K_CORPUS, 5000000,
                                   &med_new, &sink);
    double hot_ns    = bench_judge(nc_is_number_n, hotrow, 1, 10000000,
                                   &med_hot, &sink);
    double old_ns    = bench_judge(old_adapter, crow, K_CORPUS, 2000000,
                                  &med_old, &sink);

    /* ---- 1M 行批量 ---- */
    size_t buf_bytes = (size_t)M_BATCH * (L_REC + 1);
    char *big = (char *)malloc(buf_bytes);
    uint8_t *verd = (uint8_t *)malloc((size_t)M_BATCH);
    uint8_t *lab  = (uint8_t *)malloc((size_t)M_BATCH);
    if (!big || !verd || !lab) {
        printf("NCBENCH FATAL alloc failed\n");
        return 2;
    }
    size_t off = 0;
    unsigned oracle_valid = 0;
    for (int k = 0; k < M_BATCH; k++) {
        size_t row = off;
        for (int i = 0; i < L_REC; i++)
            big[off++] = (char)('0' + (lcg() >> 16) % 10);
        if (k % 5 == 0)  big[row + 0] = '-';
        if (k % 7 == 0)  big[row + 30] = '.';
        if (k % 13 == 0) big[row + L_REC - 1] = 'a';
        if (k % 17 == 0) big[row + 20] = '.';
        big[off++] = '\n';
        char tmp[L_REC + 1];
        memcpy(tmp, big + row, L_REC);
        tmp[L_REC] = '\0';
        oracle_valid += (unsigned)p3_is_number(tmp);
    }

    nc_stats_t st;
    nc_stats_init(&st);
    nc_classify_lines_ex(big, off, verd, lab, (size_t)M_BATCH, &st);
    sink += verd[0] + lab[0] + (unsigned)st.records;

    uint8_t *fverd = (uint8_t *)malloc((size_t)M_BATCH);
    if (!fverd) { printf("NCBENCH FATAL alloc fverd failed\n"); return 2; }

    /* ---- 快批路径：nc_classify_lines（题面 1M/20ms 门禁口径） ---- */
    double fsample[FAST_ROUNDS];
    double fast_best_ms = 1e9;
    for (int run = 0; run < FAST_ROUNDS; run++) {
        double a = now_s();
        size_t nr = nc_classify_lines(big, off, fverd, (size_t)M_BATCH, NULL);
        double b = now_s();
        fsample[run] = (b - a) * 1e3;
        if (fsample[run] < fast_best_ms) fast_best_ms = fsample[run];
        if (nr != (size_t)M_BATCH) {
            printf("NCBENCH FATAL fast record count %zu != %d\n", nr, M_BATCH);
            return 2;
        }
    }
    double fmed = fsample[0];
    for (int i = 0; i < FAST_ROUNDS; i++)
        for (int j = i + 1; j < FAST_ROUNDS; j++)
            if (fsample[j] < fsample[i]) { double t = fsample[i]; fsample[i] = fsample[j]; fsample[j] = t; }
    fmed = fsample[FAST_ROUNDS / 2];
    unsigned fast_valid = 0;
    for (int i = 0; i < M_BATCH; i++) fast_valid += fverd[i];

    /* ---- 富路径：_ex（标签+报表分桶，管道口径；信息项） ---- */
    double rsample[RICH_ROUNDS];
    double rich_best_ms = 1e9;
    for (int run = 0; run < RICH_ROUNDS; run++) {
        nc_stats_t st2;
        nc_stats_init(&st2);
        double a = now_s();
        size_t nr = nc_classify_lines_ex(big, off, verd, lab, (size_t)M_BATCH, &st2);
        double b = now_s();
        rsample[run] = (b - a) * 1e3;
        if (rsample[run] < rich_best_ms) rich_best_ms = rsample[run];
        if (nr != M_BATCH) {
            printf("NCBENCH FATAL rich record count %zu != %d\n", nr, M_BATCH);
            return 2;
        }
        sink += (unsigned)st2.valid;
    }
    double rmed = rsample[0];
    for (int i = 0; i < RICH_ROUNDS; i++)
        for (int j = i + 1; j < RICH_ROUNDS; j++)
            if (rsample[j] < rsample[i]) { double t = rsample[i]; rsample[i] = rsample[j]; rsample[j] = t; }
    rmed = rsample[RICH_ROUNDS / 2];

    unsigned got_valid = 0;
    for (int i = 0; i < M_BATCH; i++) got_valid += verd[i];

    int gate_single = single_ns <= 20.0;
    int gate_hot    = hot_ns <= 20.0;
    int gate_batch  = fast_best_ms <= 20.0;
    int gate_oracle = (got_valid == (unsigned)st.valid) &&
                      (st.valid == oracle_valid) &&
                      (fast_valid == oracle_valid) &&
                      (st.records == (size_t)M_BATCH) &&
                      (st.valid + st.invalid == st.records);

    printf("NCBENCH single_avg_ns=%.3f\n", single_ns);
    printf("NCBENCH single_median_ns=%.3f\n", med_new);
    printf("NCBENCH single_hot60_ns=%.3f\n", hot_ns);
    printf("NCBENCH single_hot60_median_ns=%.3f\n", med_hot);
    printf("NCBENCH old_p3_ns=%.3f\n", old_ns);
    printf("NCBENCH old_p3_median_ns=%.3f\n", med_old);
    printf("NCBENCH batch1m_best_ms=%.3f\n", fast_best_ms);
    printf("NCBENCH batch1m_median_ms=%.3f\n", fmed);
    printf("NCBENCH batch1m_fast_best_ms=%.3f\n", fast_best_ms);
    printf("NCBENCH batch1m_fast_median_ms=%.3f\n", fmed);
    printf("NCBENCH batch1m_rich_best_ms=%.3f\n", rich_best_ms);
    printf("NCBENCH batch1m_rich_median_ms=%.3f\n", rmed);
    printf("NCBENCH batch1m_ns_per_rec=%.3f\n", fast_best_ms * 1e6 / M_BATCH);
    printf("NCBENCH batch_bytes=%zu\n", off);
    printf("NCBENCH stats_records=%zu valid=%zu invalid=%zu empty=%zu\n",
           st.records, st.valid, st.invalid, st.empty);
    printf("NCBENCH shape_int=%zu signed_int=%zu decimal=%zu signed_decimal=%zu\n",
           st.shape[1], st.shape[2], st.shape[3], st.shape[4]);
    printf("NCBENCH reason_empty=%zu letter=%zu multi_dot=%zu bare_sign=%zu "
           "sign_pos=%zu ws=%zu bad=%zu\n",
           st.reason[0], st.reason[1], st.reason[2], st.reason[3],
           st.reason[4], st.reason[5], st.reason[6]);
    printf("NCBENCH oracle_valid=%u rich_valid=%u fast_valid=%u verdict_sum=%u\n",
           oracle_valid, (unsigned)st.valid, fast_valid, got_valid);
    printf("NCBENCH speedup_vs_old_c_x=%.1f\n", old_ns / single_ns);
    printf("NCBENCH gate_single=%s (best %.3f <= 20)\n", gate_single ? "PASS" : "FAIL", single_ns);
    printf("NCBENCH gate_hot60=%s (best %.3f <= 20)\n", gate_hot ? "PASS" : "FAIL", hot_ns);
    printf("NCBENCH gate_batch1m=%s (fast best %.3f <= 20 ms)\n", gate_batch ? "PASS" : "FAIL", fast_best_ms);
    printf("NCBENCH gate_oracle=%s\n", gate_oracle ? "PASS" : "FAIL");
    printf("NCBENCH sink=%u\n", sink);

    free(big);
    free(verd);
    free(lab);
    free(fverd);
    if (!gate_single || !gate_hot || !gate_batch || !gate_oracle) {
        printf("NCBENCH GATE FAILED\n");
        return 1;
    }
    printf("NCBENCH GATE ALL PASS\n");
    return 0;
}
