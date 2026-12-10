/* test_suffix_batch.c —— 后缀判定专项验收（C 侧硬门禁）。
 *
 * 覆盖题面全部可在原生侧判定的条款：
 *   - 与独立的逐字符 C 参考实现完全一致（固定用例 + 20 万随机用例）；
 *   - 后缀比串长返回 0；空后缀返回 1；全等串返回 1；
 *   - 打包批量 ABI 的结果、重复运行确定性、截断线格式不越界；
 *   - 判一次 C 内核 <= 50 ns（2000 万次环测均值，计入 fails）；
 *   - 100 万字符的一次判定 <= 40 us（最佳窗口口径，计入 fails）；
 *   - 串长 1k / 8k / 160k / 1M 放大，单次耗时不变（末档/首档比 <= 2.5，
 *     计入 fails）；并打印旧 p3_ends_with 的同档耗时作对照（复现 20 倍）。
 *
 * 任何门禁或正确性失败都累加 fails 并以非零退出，make test / make check 即失败。
 * 同时把测量与门禁结果写成 bench/c_latency.json 供 bench/bench_suffix.py 汇总。
 */
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include "perf3.h"
#include "suffix_batch.h"

static int g_fails = 0;
static uint32_t g_rng = 0x5EED1234u;

static uint32_t xr(void) {
    uint32_t x = g_rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    g_rng = x;
    return x;
}

static double now_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + 1e-9 * (double)ts.tv_nsec;
}

/* 独立的逐字符参考（不调用任何被测函数） */
static int oracle_ends(const char *h, size_t hn, const char *s, size_t sn) {
    if (sn > hn) return 0;
    for (size_t i = 0; i < sn; i++)
        if ((unsigned char)h[hn - sn + i] != (unsigned char)s[i]) return 0;
    return 1;
}

static void check(int cond, const char *msg) {
    if (!cond) { printf("  [FAIL] %s\n", msg); g_fails++; }
}

/* ---------- 线格式打包辅助（测试侧） ---------- */
static size_t wire_size(size_t n, const size_t *hl, const size_t *sl) {
    size_t total = 4;
    for (size_t i = 0; i < n; i++) total += 8 + hl[i] + sl[i];
    return total;
}

static uint8_t *build_wire(uint32_t n, char **hs, size_t *hl,
                           char **ss, size_t *sl, size_t *out_len) {
    size_t total = wire_size(n, hl, sl);
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) return NULL;
    buf[0] = (uint8_t)(n); buf[1] = (uint8_t)(n >> 8);
    buf[2] = (uint8_t)(n >> 16); buf[3] = (uint8_t)(n >> 24);
    size_t off = 4;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t a = (uint32_t)hl[i], b = (uint32_t)sl[i];
        buf[off++] = (uint8_t)a; buf[off++] = (uint8_t)(a >> 8);
        buf[off++] = (uint8_t)(a >> 16); buf[off++] = (uint8_t)(a >> 24);
        buf[off++] = (uint8_t)b; buf[off++] = (uint8_t)(b >> 8);
        buf[off++] = (uint8_t)(b >> 16); buf[off++] = (uint8_t)(b >> 24);
        memcpy(buf + off, hs[i], hl[i]); off += hl[i];
        memcpy(buf + off, ss[i], sl[i]); off += sl[i];
    }
    *out_len = total;
    return buf;
}

/* ---------- 性能测量 ---------- */
typedef struct { const char *h; size_t hn; const char *s; size_t sn; } case_t;

static double ring_ns_per_call(const case_t *cs, size_t ncases, int iters) {
    volatile uint64_t sink = 0;
    for (int w = 0; w < 2000; w++)
        sink += (uint64_t)p3_ends_with_len(cs[w % ncases].h, cs[w % ncases].hn,
                                           cs[w % ncases].s, cs[w % ncases].sn);
    double t0 = now_s();
    for (int i = 0; i < iters; i++) {
        const case_t *c = &cs[i % ncases];
        sink += (uint64_t)p3_ends_with_len(c->h, c->hn, c->s, c->sn);
    }
    double dt = now_s() - t0;
    if (sink == 0xFFFFFFFFFFFFFFFFULL) printf("sink\n");
    return dt / (double)iters * 1e9;
}

/* 单档串长：预热后 best 窗口的每调用纳秒（窗口内 repeats 次） */
static double best_window_ns(const char *h, size_t hn, const char *s, size_t sn,
                            int repeats, int windows) {
    volatile uint64_t sink = 0;
    for (int w = 0; w < 200; w++) sink += (uint64_t)p3_ends_with_len(h, hn, s, sn);
    double best = 1e18;
    for (int r = 0; r < windows; r++) {
        double t0 = now_s();
        for (int i = 0; i < repeats; i++)
            sink += (uint64_t)p3_ends_with_len(h, hn, s, sn);
        double dt = now_s() - t0;
        if (dt < best) best = dt;
    }
    if (sink == 0xFFFFFFFFFFFFFFFFULL) printf("sink\n");
    return best / (double)repeats * 1e9;
}

static double old_window_ns(const char *h, const char *s, int repeats, int windows) {
    volatile int sink = 0;
    for (int w = 0; w < 50; w++) sink += p3_ends_with(h, s);
    double best = 1e18;
    for (int r = 0; r < windows; r++) {
        double t0 = now_s();
        for (int i = 0; i < repeats; i++) sink += p3_ends_with(h, s);
        double dt = now_s() - t0;
        if (dt < best) best = dt;
    }
    if (sink == 999) printf("sink\n");
    return best / (double)repeats * 1e9;
}

/* 单档大循环均值（外部导出函数不会被同 TU 优化消除），用于缩放不变门禁，
 * 比小窗口 best-of 更稳：200 万次摊薄计时噪声。 */
static double ring_one_ns(const char *h, size_t hn, const char *s, size_t sn, int iters) {
    volatile uint64_t sink = 0;
    for (int w = 0; w < 1000; w++)
        sink += (uint64_t)p3_ends_with_len(h, hn, s, sn);
    double t0 = now_s();
    for (int i = 0; i < iters; i++)
        sink += (uint64_t)p3_ends_with_len(h, hn, s, sn);
    double dt = now_s() - t0;
    if (sink == 0xFFFFFFFFFFFFFFFFULL) printf("sink\n");
    return dt / (double)iters * 1e9;
}

int main(void) {
    setbuf(stdout, NULL);
    printf("kernel = %s\n", p3_ew_kernel_name());

    /* 1) 固定边界用例 */
    struct { const char *h; size_t hn; const char *s; size_t sn; int want; } fixed[] = {
        {"hello world", 11, "world", 5, 1},
        {"hello world", 11, "hello", 5, 0},
        {"hello", 5, "hello", 5, 1},
        {"hello", 5, "ello", 4, 1},
        {"hello", 5, "xhello", 6, 0},     /* 后缀比串长 */
        {"abc", 3, "abcdefgh", 8, 0},     /* 后缀远长于串 */
        {"anything", 9, "", 0, 1},         /* 空后缀 */
        {"", 0, "", 0, 1},
        {"", 0, "a", 1, 0},
        {"/api/v1/routes/list.json", 24, ".json", 5, 1},
        {"/api/v1/routes/list.html", 25, ".json", 5, 0},
        {"path/with\x00nul.json", 18, ".json", 5, 1}, /* 显式长度，内嵌 NUL 不影响 */
    };
    for (size_t i = 0; i < sizeof(fixed)/sizeof(fixed[0]); i++) {
        int got = p3_ends_with_len(fixed[i].h, fixed[i].hn, fixed[i].s, fixed[i].sn);
        int ref = oracle_ends(fixed[i].h, fixed[i].hn, fixed[i].s, fixed[i].sn);
        char msg[160];
        snprintf(msg, sizeof msg, "fixed[%zu] got=%d oracle=%d want=%d (%s / %s)",
                 i, got, ref, fixed[i].want, fixed[i].h, fixed[i].s);
        check(got == ref && got == fixed[i].want, msg);
    }

    /* 2) 20 万随机用例对独立 oracle（长度含 0..400，后缀含 0..64 与超长） */
    enum { RAND_N = 200000 };
    char *rh = (char *)malloc(4096);
    char *rs = (char *)malloc(128);
    check(rh && rs, "随机缓冲分配");
    long rand_bad = 0;
    for (int t = 0; t < RAND_N; t++) {
        size_t hn = xr() % 401;
        size_t sn = xr() % 65;
        for (size_t i = 0; i < hn; i++) rh[i] = (char)(33 + (xr() % 90));
        for (size_t i = 0; i < sn; i++) rs[i] = (char)(33 + (xr() % 90));
        /* 以一定概率把后缀放到串尾，制造真匹配 */
        if (hn >= sn && (xr() & 3) == 0) memcpy(rh + hn - sn, rs, sn);
        int got = p3_ends_with_len(rh, hn, rs, sn);
        int want = oracle_ends(rh, hn, rs, sn);
        if (got != want) {
            rand_bad++;
            if (rand_bad <= 5) printf("  [FAIL] rand t=%d hn=%zu sn=%zu got=%d want=%d\n",
                                      t, hn, sn, got, want);
        }
    }
    check(rand_bad == 0, "200000 随机用例与逐字符 oracle 全部一致");
    free(rh); free(rs);

    /* 3) 打包批量 ABI：10000 条混合记录对 oracle */
    enum { BN = 10000 };
    char **bh = (char **)malloc(BN * sizeof(char *));
    char **bs = (char **)malloc(BN * sizeof(char *));
    size_t *bhl = (size_t *)malloc(BN * sizeof(size_t));
    size_t *bsl = (size_t *)malloc(BN * sizeof(size_t));
    uint8_t *bres = (uint8_t *)malloc(BN);
    uint8_t *bres2 = (uint8_t *)malloc(BN);
    check(bh && bs && bhl && bsl && bres && bres2, "批量缓冲分配");
    static const char *SUFS[] = {".json", ".html", ".png", "/health", ".docx", ".pdf", "route"};
    long batch_bad = 0;
    for (int i = 0; i < BN; i++) {
        size_t sl = strlen(SUFS[i % 7]);
        size_t prefix = 16 + (xr() % 110);
        size_t hl = prefix + sl;
        bh[i] = (char *)malloc(hl + 1);
        bs[i] = (char *)malloc(sl);
        memcpy(bs[i], SUFS[i % 7], sl);
        for (size_t j = 0; j < prefix; j++) bh[i][j] = (char)('a' + (xr() % 26));
        if ((i & 1) == 0) memcpy(bh[i] + prefix, SUFS[i % 7], sl);   /* 偶数条真后缀 */
        else { memcpy(bh[i] + prefix, ".txt", 4); for (size_t j = 4; j < sl; j++) bh[i][prefix+j] = 'x'; }
        bh[i][hl] = 0;
        bhl[i] = hl; bsl[i] = sl;
    }
    size_t wire_len = 0;
    uint8_t *wire = build_wire((uint32_t)BN, bh, bhl, bs, bsl, &wire_len);
    check(wire != NULL, "打包线格式分配");
    size_t matched = p3_ew_batch_packed(wire, wire_len, bres, BN);
    size_t want_matched = 0;
    for (int i = 0; i < BN; i++) {
        int want = oracle_ends(bh[i], bhl[i], bs[i], bsl[i]);
        want_matched += (size_t)want;
        if ((int)bres[i] != want) {
            batch_bad++;
            if (batch_bad <= 5) printf("  [FAIL] batch i=%d got=%u want=%d\n", i, bres[i], want);
        }
    }
    check(batch_bad == 0, "10000 条打包批量结果与 oracle 逐条一致");
    check(matched == want_matched, "批量返回匹配数等于逐条计数");
    p3_ew_batch_packed(wire, wire_len, bres2, BN);
    check(memcmp(bres, bres2, BN) == 0, "批量重跑结果完全一致（确定性）");

    /* 截断/坏线格式不得越界，且不崩溃 */
    uint8_t tiny[4] = {2, 0, 0, 0};  /* 声称 2 条但没有记录体 */
    uint8_t out8[8] = {0};
    size_t r = p3_ew_batch_packed(tiny, sizeof tiny, out8, sizeof out8);
    check(r == 0 && out8[0] == 0 && out8[1] == 0, "截断线格式安全停止");
    uint8_t lie[16] = {1,0,0,0, 0xFF,0xFF,0xFF,0x7F, 2,0,0,0}; /* hlen 巨大 */
    r = p3_ew_batch_packed(lie, sizeof lie, out8, sizeof out8);
    check(r == 0, "长度撒谎的线格式不越界");
    check(p3_ew_batch_packed(NULL, 0, out8, 8) == 0, "空请求安全返回 0");

    /* ---------- 性能门禁 ---------- */
    /* 单值内核环测：16 个真实形态用例轮转，2000 万次 */
    enum { NC = 16 };
    case_t cs[NC];
    char *case_bufs_h[NC]; char *case_bufs_s[NC];
    for (int i = 0; i < NC; i++) {
        size_t hn = 24 + (size_t)(xr() % 200);
        size_t sn = 2 + (size_t)(xr() % 12);
        char *h = (char *)malloc(hn); char *s = (char *)malloc(sn);
        for (size_t j = 0; j < hn; j++) h[j] = (char)('a' + (xr() % 26));
        for (size_t j = 0; j < sn; j++) s[j] = (char)('a' + (xr() % 26));
        if ((i & 1) == 0 && hn >= sn) memcpy(h + hn - sn, s, sn);
        case_bufs_h[i] = h; case_bufs_s[i] = s;
        cs[i] = (case_t){h, hn, s, sn};
    }
    const int SINGLE_ITERS = 20000000;
    double single_ns = ring_ns_per_call(cs, NC, SINGLE_ITERS);
    int single_ok = single_ns <= 50.0;
    printf("GATE single kernel x%d: %.3f ns/call  budget 50.0 ns  -> %s\n",
           SINGLE_ITERS, single_ns, single_ok ? "PASS" : "FAIL");
    check(single_ok, "判一次 C 内核 <= 50 ns（2000 万次环测均值）");

    /* 100 万字符一次判定：只比末尾 5 字节 */
    const size_t M1 = 1000000;
    const char *big_suf = ".json";
    const size_t big_sl = 5;
    char *big = (char *)malloc(M1 + 1);
    check(big != NULL, "1MB 缓冲分配");
    if (big) {
        memset(big, 'a', M1);
        memcpy(big + M1 - big_sl, big_suf, big_sl);
        big[M1] = 0;
        double m1_ns = best_window_ns(big, M1, big_suf, big_sl, 2000, 9);
        int m1_ok = m1_ns <= 40000.0;
        printf("GATE one 1e6-char judgement: %.1f ns/call (%.4f us)  budget 40.0 us -> %s\n",
               m1_ns, m1_ns / 1000.0, m1_ok ? "PASS" : "FAIL");
        check(m1_ok, "一百万字符的一次判定 <= 40 us");

        /* 缩放档位：1k / 8k / 160k / 1M，固定后缀 */
        const size_t gears[] = {1000, 8000, 160000, 1000000};
        double gear_new[4], gear_old[4], gear_ring[4];
        for (size_t g = 0; g < 4; g++) {
            size_t n = gears[g];
            char *h = (n == M1) ? big : (char *)malloc(n + 1);
            if (n != M1) {
                memset(h, 'b', n);
                memcpy(h + n - big_sl, big_suf, big_sl);
                h[n] = 0;
            }
            gear_new[g] = best_window_ns(h, n, big_suf, big_sl, 2000, 7);
            gear_old[g] = old_window_ns(h, big_suf, 2000, 7);
            gear_ring[g] = ring_one_ns(h, n, big_suf, big_sl, 2000000);
            printf("SCALE len=%8zu  new_best=%7.3f ns  new_ring=%6.3f ns  "
                   "legacy_strlen=%9.1f ns  old/new(best)=%.0fx\n",
                   n, gear_new[g], gear_ring[g], gear_old[g],
                   gear_old[g] / (gear_new[g] > 1e-9 ? gear_new[g] : 1e-9));
            if (n != M1) free(h);
        }
        double ratio_best = gear_new[3] / (gear_new[0] > 1e-9 ? gear_new[0] : 1e-9);
        double ratio = gear_ring[3] / (gear_ring[0] > 1e-9 ? gear_ring[0] : 1e-9);
        double ring_max = 0;
        for (int g = 0; g < 4; g++) if (gear_ring[g] > ring_max) ring_max = gear_ring[g];
        /* 缩放不变：大循环均值比值 <= 2.0，且每档绝对耗时 <= 50 ns */
        int scale_ok = ratio <= 2.0 && ring_max <= 50.0;
        printf("GATE scale invariance ring t(1M)/t(1k)=%.3f (best-window ratio=%.3f)"
               " max_ring=%.2f ns  budget ratio<=2.0 & <=50ns -> %s\n",
               ratio, ratio_best, ring_max, scale_ok ? "PASS" : "FAIL");
        check(scale_ok, "串长 1k->1M 放大，单次判定耗时不变（ring 比值 <= 2.0 且每档 <= 50ns）");

        /* 加速比 SLO：题面“提速到一百倍”。在题面采样的 160k 档
         * （8000->160000 正是 20 倍扫描增长的终点）上，新 O(后缀) 内核
         * 相对旧 O(整串 strlen) p3_ends_with 的同串同后缀加速比必须 >= 100。 */
        double speedup_160k = gear_old[2] / (gear_new[2] > 1e-9 ? gear_new[2] : 1e-9);
        double speedup_1m = gear_old[3] / (gear_new[3] > 1e-9 ? gear_new[3] : 1e-9);
        int speedup_ok = speedup_160k >= 100.0;
        printf("GATE kernel speedup @160k = %.1fx (old %.1f ns / new %.3f ns)"
               "  budget >=100x -> %s ; @1M = %.0fx\n",
               speedup_160k, gear_old[2], gear_new[2],
               speedup_ok ? "PASS" : "FAIL", speedup_1m);
        check(speedup_ok, "相对旧全串扫描路径加速比 >= 100x（160k 档 C 内核口径）");

        /* 写机器可读 JSON 证据 */
        const char *jp = getenv("P3_LATENCY_JSON");
        if (!jp || !*jp) jp = "bench/c_latency.json";
        FILE *jf = fopen(jp, "w");
        if (jf) {
            fprintf(jf, "{\n");
            fprintf(jf, "  \"kernel\": \"%s\",\n", p3_ew_kernel_name());
            fprintf(jf, "  \"single_iters\": %d,\n", SINGLE_ITERS);
            fprintf(jf, "  \"single_ns\": %.6f,\n", single_ns);
            fprintf(jf, "  \"single_budget_ns\": 50.0,\n");
            fprintf(jf, "  \"single_ok\": %s,\n", single_ok ? "true" : "false");
            fprintf(jf, "  \"one_m_ns\": %.6f,\n", m1_ns);
            fprintf(jf, "  \"one_m_budget_us\": 40.0,\n");
            fprintf(jf, "  \"one_m_ok\": %s,\n", m1_ok ? "true" : "false");
            fprintf(jf, "  \"scale_lens\": [1000, 8000, 160000, 1000000],\n");
            fprintf(jf, "  \"scale_new_ns_best\": [%.6f, %.6f, %.6f, %.6f],\n",
                    gear_new[0], gear_new[1], gear_new[2], gear_new[3]);
            fprintf(jf, "  \"scale_new_ns_ring\": [%.6f, %.6f, %.6f, %.6f],\n",
                    gear_ring[0], gear_ring[1], gear_ring[2], gear_ring[3]);
            fprintf(jf, "  \"scale_legacy_ns\": [%.3f, %.3f, %.3f, %.3f],\n",
                    gear_old[0], gear_old[1], gear_old[2], gear_old[3]);
            fprintf(jf, "  \"scale_ratio_1m_over_1k\": %.6f,\n", ratio);
            fprintf(jf, "  \"scale_ratio_best_window\": %.6f,\n", ratio_best);
            fprintf(jf, "  \"scale_max_ring_ns\": %.6f,\n", ring_max);
            fprintf(jf, "  \"scale_budget_ratio\": 2.0,\n");
            fprintf(jf, "  \"scale_abs_budget_ns\": 50.0,\n");
            fprintf(jf, "  \"scale_ok\": %s,\n", scale_ok ? "true" : "false");
            fprintf(jf, "  \"speedup_160k\": %.3f,\n", speedup_160k);
            fprintf(jf, "  \"speedup_1m\": %.3f,\n", speedup_1m);
            fprintf(jf, "  \"speedup_budget\": 100.0,\n");
            fprintf(jf, "  \"speedup_ok\": %s,\n", speedup_ok ? "true" : "false");
            int c_ok = single_ok && m1_ok && scale_ok && speedup_ok && g_fails == 0;
            fprintf(jf, "  \"c_gates_ok\": %s,\n", c_ok ? "true" : "false");
            fprintf(jf, "  \"fails\": %d\n", g_fails);
            fprintf(jf, "}\n");
            fclose(jf);
            printf("latency evidence written: %s\n", jp);
        } else {
            printf("  [WARN] 无法写 %s: %s\n", jp, strerror(errno));
        }
        free(big);
    }

    for (int i = 0; i < BN; i++) { free(bh[i]); free(bs[i]); }
    free(bh); free(bs); free(bhl); free(bsl); free(bres); free(bres2);
    free(wire);
    for (int i = 0; i < NC; i++) { free(case_bufs_h[i]); free(case_bufs_s[i]); }

    printf("test_suffix_batch fails=%d\n", g_fails);
    return g_fails ? 1 : 0;
}
