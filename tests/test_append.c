/*
 * p3_append 专项验收：题面五条硬判据逐条断言 + 边界/随机差分 + 规模 SLO。
 *
 *   C1 追加之后长度等于两段之和（返回值与 strlen 都必须是 la + lb）；
 *   C2 追加空串时输出等于原来那条（逐字节，含终止符位置）；
 *   C3 追加之后原串内容一个字符都没动（dst 前缀与 A 快照逐字节相同，
 *      且 src 不被修改）；
 *   C4 两段都为空时输出为空；
 *   C5 两千万 <= 27 ms、四千万 <= 54 ms（每次调用都是一次真实操作，
 *      保留全部轮次样本，报告 min/median/max，不只用 best）。
 *
 * 另覆盖：追加段长度 0/1/2/3/... 及各种字长边界（奇偶问题的根因区）、
 * cap 截断契约、UTF-8 多字节串、2 万组随机差分。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include "perf3.h"

static int failures = 0;
static int total_checks = 0;

static void check(int cond, const char *what) {
    total_checks++;
    if (!cond) {
        printf("FAIL  %s\n", what);
        failures++;
    } else {
        printf("ok    %s\n", what);
    }
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

static uint64_t rng_state = 0x123456789abcdef0ULL;
static uint64_t rng_next(void) {
    uint64_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    rng_state = x;
    return x;
}

/*
 * 跑一次追加并做完整核对。a/b 是长度显式给出的字节串（不含 NUL 也可），
 * cap 为 dst 缓冲区总容量；cap==0 时按精确容量 la+lb+1 分配。
 * 返回 1 表示该用例全部断言通过。
 */
static int run_append_case(const char *name,
                            const unsigned char *a, size_t la,
                            const unsigned char *b, size_t lb,
                            size_t cap) {
    int ok = 1;
    if (cap == 0) cap = la + lb + 1;
    unsigned char *dst = (unsigned char *)malloc(cap ? cap : 1);
    unsigned char *a_snap = (unsigned char *)malloc(la ? la : 1);
    unsigned char *b_snap = (unsigned char *)malloc(lb ? lb : 1);
    if (!dst || !a_snap || !b_snap) {
        printf("FAIL  %s (alloc)\n", name);
        return 0;
    }
    memcpy(dst, a, la);
    if (la < cap) dst[la] = 0;          /* 原串在缓冲区内是 NUL 结尾 */
    memcpy(a_snap, a, la);
    memcpy(b_snap, b, lb);

    size_t ret = p3_append((char *)dst, cap, (const char *)b);

    /* src 一个字节都不能被改 */
    if (memcmp(b, b_snap, lb) != 0) {
        printf("FAIL  %s: src modified\n", name);
        ok = 0;
    }
    /* 原串前缀一个字符都不能动 */
    if (memcmp(dst, a_snap, la) != 0) {
        printf("FAIL  %s: original prefix changed\n", name);
        ok = 0;
    }

    if (cap >= la + lb + 1) {
        /* 精确容纳：五条判据里的长度/拼接/终止符 */
        if (ret != la + lb) {
            printf("FAIL  %s: ret=%zu expected %zu\n", name, ret, la + lb);
            ok = 0;
        }
        if (strlen((char *)dst) != la + lb) {
            printf("FAIL  %s: strlen=%zu expected %zu\n",
                   name, strlen((char *)dst), la + lb);
            ok = 0;
        }
        if (dst[la + lb] != 0) {
            printf("FAIL  %s: missing NUL at %zu\n", name, la + lb);
            ok = 0;
        }
        if (memcmp(dst + la, b, lb) != 0) {
            printf("FAIL  %s: appended bytes mismatch\n", name);
            ok = 0;
        }
    } else {
        /* 容量不足：按 cap-1-la 截断，返回实际长度，仍 NUL 结尾 */
        size_t room = cap > la ? cap - 1 - la : 0;
        size_t want_k = lb < room ? lb : room;
        size_t want_ret = la + want_k;
        if (ret != want_ret) {
            printf("FAIL  %s: truncated ret=%zu expected %zu\n", name, ret, want_ret);
            ok = 0;
        }
        if (dst[want_ret] != 0) {
            printf("FAIL  %s: truncated NUL missing\n", name);
            ok = 0;
        }
        if (memcmp(dst + la, b, want_k) != 0) {
            printf("FAIL  %s: truncated tail mismatch\n", name);
            ok = 0;
        }
    }

    if (!ok) printf("      case: la=%zu lb=%zu cap=%zu ret=%zu\n", la, lb, cap, ret);
    free(dst);
    free(a_snap);
    free(b_snap);
    return ok;
}

static void check_case(const char *name,
                       const unsigned char *a, size_t la,
                       const unsigned char *b, size_t lb, size_t cap) {
    check(run_append_case(name, a, la, b, lb, cap), name);
}

/* 规模计时：A、B 均为确定性非 NUL 填充；每轮在计时外把 dst 复位成 A。 */
typedef struct {
    double samples[11];
    int rounds;
    double min_ms, median_ms, max_ms;
} bench_result;

static int bench_big(size_t n, size_t m, const char *shape, double slo_ms,
                     bench_result *res) {
    size_t cap = n + m + 1;
    unsigned char *a = (unsigned char *)malloc(n + 1);
    unsigned char *b = (unsigned char *)malloc(m + 1);
    unsigned char *dst = (unsigned char *)malloc(cap);
    if (!a || !b || !dst) { free(a); free(b); free(dst); return -1; }

    for (size_t i = 0; i < n; i++) a[i] = (unsigned char)('A' + (i % 26));
    a[n] = 0;
    for (size_t i = 0; i < m; i++) b[i] = (unsigned char)('b' + (i % 26));
    b[m] = 0;
    memcpy(dst, a, n + 1);

    enum { R = 9 };
    res->rounds = R;
    /* 预热一轮（含可能的页/缓存冷启动），不计入样本 */
    p3_append((char *)dst, cap, (const char *)b);
    memcpy(dst, a, n + 1);

    for (int r = 0; r < R; r++) {
        memcpy(dst, a, n + 1);              /* 复位：计时外 */
        double t0 = now_ms();
        size_t ret = p3_append((char *)dst, cap, (const char *)b);
        double dt = now_ms() - t0;
        res->samples[r] = dt;
        if (ret != n + m) {
            printf("FAIL  bench %s n=%zu m=%zu ret=%zu\n", shape, n, m, ret);
            free(a); free(b); free(dst);
            return -2;
        }
    }

    /* 最后一轮的结果做完整内容核对 */
    int content_ok = (memcmp(dst, a, n) == 0 && memcmp(dst + n, b, m) == 0
                      && dst[n + m] == 0);
    if (!content_ok) {
        printf("FAIL  bench %s: big content mismatch\n", shape);
        free(a); free(b); free(dst);
        return -3;
    }

    double sorted[R];
    for (int i = 0; i < R; i++) sorted[i] = res->samples[i];
    for (int i = 1; i < R; i++) {
        double key = sorted[i];
        int j = i - 1;
        while (j >= 0 && sorted[j] > key) { sorted[j + 1] = sorted[j]; j--; }
        sorted[j + 1] = key;
    }
    res->min_ms = sorted[0];
    res->median_ms = sorted[R / 2];
    res->max_ms = sorted[R - 1];

    printf("APPENDBENCH scale=%zu shape=%s rounds=%d samples_ms=[", n, shape, R);
    for (int i = 0; i < R; i++) printf("%s%.3f", i ? "," : "", res->samples[i]);
    printf("] min=%.3f median=%.3f max=%.3f slo_ms=%.1f",
           res->min_ms, res->median_ms, res->max_ms, slo_ms);
    printf(" median_pass=%d all_pass=%d\n",
           res->median_ms <= slo_ms, res->max_ms <= slo_ms);

    free(a);
    free(b);
    free(dst);
    return 0;
}

int main(void) {
    setbuf(stdout, NULL);

    /* ---- C2/C4 题面点名的空串情形 ---- */
    check_case("empty appended segment keeps original",
               (const unsigned char *)"keep me whole", 13,
               (const unsigned char *)"", 0, 0);
    check_case("both segments empty -> empty output",
               (const unsigned char *)"", 0,
               (const unsigned char *)"", 0, 0);
    check_case("empty original, non-empty append",
               (const unsigned char *)"", 0,
               (const unsigned char *)"hello", 5, 0);

    /* ---- C1 + 奇偶采样：追加长度 0..48 全扫，原串取多种长度 ---- */
    {
        static const size_t la_list[] = {0, 1, 2, 3, 7, 8, 15, 16, 31, 32, 63, 64};
        unsigned char b[512];
        for (size_t li = 0; li < sizeof(la_list) / sizeof(la_list[0]); li++) {
            size_t la = la_list[li];
            unsigned char a[128];
            for (size_t i = 0; i < la && i < sizeof(a); i++) a[i] = (unsigned char)('A' + (i % 26));
            for (size_t lb = 0; lb <= 48; lb++) {
                for (size_t i = 0; i < lb; i++) b[i] = (unsigned char)('x' + (i % 7));
                b[lb] = 0;   /* C 字符串契约：src 必须 NUL 结尾 */
                char nm[96];
                snprintf(nm, sizeof nm, "grid la=%zu lb=%zu (%s)",
                         la, lb, (lb & 1) ? "odd" : "even");
                check_case(nm, a, la, b, lb, 0);
            }
        }
    }

    /* ---- 字长/向量边界长度（奇偶缺陷最容易藏在尾巴上） ---- */
    {
        static const size_t lens[] = {
            0, 1, 2, 3, 4, 5, 7, 8, 9, 15, 16, 17, 31, 32, 33,
            63, 64, 65, 127, 128, 129, 255, 256, 257, 1023, 1024, 1025,
            4095, 4096, 4097
        };
        size_t nl = sizeof(lens) / sizeof(lens[0]);
        for (size_t ia = 0; ia < nl; ia++) {
            size_t la = lens[ia];
            unsigned char *a = malloc(la ? la : 1);
            for (size_t i = 0; i < la; i++) a[i] = (unsigned char)(1 + (i % 250));
            for (size_t ib = 0; ib < nl; ib++) {
                size_t lb = lens[ib];
                unsigned char *b = malloc(lb + 1);
                for (size_t i = 0; i < lb; i++) b[i] = (unsigned char)(1 + ((i * 37) % 250));
                b[lb] = 0;
                char nm[128];
                snprintf(nm, sizeof nm, "word-boundary la=%zu lb=%zu", la, lb);
                check(run_append_case(nm, a, la, b, lb, 0), nm);
                free(b);
            }
            free(a);
        }
    }

    /* ---- UTF-8 多字节：按字节精确拼接，中文段奇偶字节数都对 ---- */
    check_case("utf8 even-byte append",
               (const unsigned char *)"原串两千万", 15,   /* 5 个汉字 = 15 字节 */
               (const unsigned char *)"追加", 6, 0);       /* 2 个汉字 = 6 字节（偶） */
    check_case("utf8 odd-byte append",
               (const unsigned char *)"原串两千万", 15,
               (const unsigned char *)"追加x", 7, 0);     /* 6+1 = 7 字节（奇） */

    /* ---- C3：长原串前缀快照逐字节不动 ---- */
    {
        size_t n = 1 << 20, m = 1000;
        unsigned char *a = malloc(n + 1), *b = malloc(m + 1), *dst = malloc(n + m + 1);
        unsigned char *snap = malloc(n + 1);
        if (a && b && dst && snap) {
            for (size_t i = 0; i < n; i++) a[i] = (unsigned char)(i % 251 + 1);
            a[n] = 0;
            for (size_t i = 0; i < m; i++) b[i] = (unsigned char)(i % 251 + 1);
            b[m] = 0;
            memcpy(dst, a, n + 1);
            memcpy(snap, a, n + 1);
            size_t ret = p3_append((char *)dst, n + m + 1, (const char *)b);
            /* 原串的 n 个字符逐字节不动；位置 n 原先是终止符，也是追加起点 */
            int ok = (ret == n + m && memcmp(dst, snap, n) == 0
                      && dst[n] == b[0]
                      && memcmp(dst + n, b, m) == 0);
            check(ok, "1MiB original prefix byte-identical after append");
        } else {
            check(0, "1MiB original prefix byte-identical after append (alloc)");
        }
        free(a); free(b); free(dst); free(snap);
    }

    /* ---- cap 截断契约 ---- */
    check_case("cap exact fit", (const unsigned char *)"abc", 3,
               (const unsigned char *)"xyz", 3, 7);
    check_case("cap truncates one byte", (const unsigned char *)"abc", 3,
               (const unsigned char *)"xyz", 3, 5);   /* room=1 -> "abcz" */
    check_case("cap leaves only NUL room", (const unsigned char *)"abc", 3,
               (const unsigned char *)"xyz", 3, 4);  /* room=0 -> "abc" */
    check_case("cap=1 empty original", (const unsigned char *)"", 0,
               (const unsigned char *)"x", 1, 1);
    {
        int ok = (p3_append(NULL, 4, "x") == 0);
        check(ok, "NULL dst guarded");
        char dummy[1] = {0};
        ok = (p3_append(dummy, 0, "x") == 0);
        check(ok, "cap=0 returns without write");
        ok = (p3_append(dummy, sizeof dummy, NULL) == 0 && dummy[0] == 0);
        check(ok, "NULL src yields empty append");
    }

    /* ---- 随机差分 20000 组（短）+ 200 组（最长 200k） ---- */
    {
        int bad = 0;
        for (int t = 0; t < 20000; t++) {
            size_t la = (size_t)(rng_next() % 257);
            size_t lb = (size_t)(rng_next() % 513);
            unsigned char *a = malloc(la ? la : 1);
            unsigned char *b = malloc(lb + 1);
            for (size_t i = 0; i < la; i++) a[i] = (unsigned char)(1 + rng_next() % 255);
            for (size_t i = 0; i < lb; i++) b[i] = (unsigned char)(1 + rng_next() % 255);
            b[lb] = 0;
            char nm[64];
            snprintf(nm, sizeof nm, "fuzz short #%d", t);
            if (!run_append_case(nm, a, la, b, lb, 0)) bad++;
            free(a); free(b);
            if (bad > 5) break;
        }
        check(bad == 0, "20000 random differential cases");

        bad = 0;
        for (int t = 0; t < 200; t++) {
            size_t la = (size_t)(rng_next() % 200000) + 1;
            size_t lb = (size_t)(rng_next() % 200000) + 1;
            unsigned char *a = malloc(la + 1);
            unsigned char *b = malloc(lb + 1);
            for (size_t i = 0; i < la; i++) a[i] = (unsigned char)(1 + rng_next() % 255);
            a[la] = 0;
            for (size_t i = 0; i < lb; i++) b[i] = (unsigned char)(1 + rng_next() % 255);
            b[lb] = 0;
            char nm[64];
            snprintf(nm, sizeof nm, "fuzz large #%d", t);
            if (!run_append_case(nm, a, la, b, lb, 0)) bad++;
            free(a); free(b);
            if (bad > 3) break;
        }
        check(bad == 0, "200 large random differential cases");
    }

    /* ---- C5：规模 SLO（两种形态；阈值即题面 27/54 ms） ---- */
    {
        bench_result r1, r2, r3, r4;
        int rc;
        rc = bench_big(20000000, 64, "tail20M", 27.0, &r1);
        check(rc == 0, "20M tail workload correct");
        if (rc == 0) {
            check(r1.median_ms <= 27.0, "20M tail median <= 27 ms");
            check(r1.max_ms <= 27.0, "20M tail every round <= 27 ms");
        }
        rc = bench_big(20000000, 20000000, "pair20M+20M", 27.0, &r2);
        check(rc == 0, "20M+20M pair workload correct");
        if (rc == 0) {
            check(r2.median_ms <= 27.0, "20M pair median <= 27 ms");
            check(r2.max_ms <= 27.0, "20M pair every round <= 27 ms");
        }
        rc = bench_big(40000000, 64, "tail40M", 54.0, &r3);
        check(rc == 0, "40M tail workload correct");
        if (rc == 0) {
            check(r3.median_ms <= 54.0, "40M tail median <= 54 ms");
            check(r3.max_ms <= 54.0, "40M tail every round <= 54 ms");
        }
        rc = bench_big(40000000, 40000000, "pair40M+40M", 54.0, &r4);
        check(rc == 0, "40M+40M pair workload correct");
        if (rc == 0) {
            check(r4.median_ms <= 54.0, "40M pair median <= 54 ms");
            check(r4.max_ms <= 54.0, "40M pair every round <= 54 ms");
        }
    }

    printf("\n%d checks, %d failed\n", total_checks, failures);
    if (failures) {
        printf("APPEND TEST FAILED\n");
        return 1;
    }
    printf("all checks passed\n");
    return 0;
}
