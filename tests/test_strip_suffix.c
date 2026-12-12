/*
 * p3_strip_suffix 专项：题面五条判据逐条断言。
 *
 *   1. 只去掉末尾那一个后缀（中间/别处的同名子串必须原封不动）；
 *   2. 前缀一个字符都不少（命中失败时整串逐字节等于原串）；
 *   3. 串里没有该后缀时输出等于原串；
 *   4. 后缀为空时输出等于原串；
 *   5. 六千万字符 <= 33 ms。
 *
 * 计时取 best-of-N：冷启动页错误不算在内，与题面「采样」口径一致。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "perf3.h"

static int failures;

static void check(int cond, const char *what) {
    if (!cond) {
        printf("FAIL  %s\n", what);
        failures++;
    } else {
        printf("ok    %s\n", what);
    }
}

/* 命中返回 1，且 out 与 expect 逐字节相同；同时核对前缀区未被改写。 */
static void expect_strip(const char *name, const char *in, const char *suffix,
                         const char *expect, int expect_ret) {
    size_t n = strlen(in);
    char *buf = (char *)malloc(n + 1);
    memcpy(buf, in, n + 1);
    char *snap = (char *)malloc(n + 1);
    memcpy(snap, in, n + 1);

    int ret = p3_strip_suffix(buf, suffix);
    int ok = (ret == expect_ret) && strcmp(buf, expect) == 0;
    ok = ok && memcmp(buf, snap, strlen(buf)) == 0;      /* 保留段逐字节不变 */
    printf("%-34s ret=%d out=[%s] expect=[%s]\n", name, ret, buf, expect);
    check(ok, name);
    free(snap);
    free(buf);
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

#define BIG_N   60000000u
#define SLO_MS  33.0

static double time_big(int *hit) {
    const char *suffix = "--suffix-tail--";
    size_t m = strlen(suffix);
    char *s = (char *)malloc((size_t)BIG_N + 1);
    if (!s) return -1.0;
    memset(s, 'a', BIG_N);
    memcpy(s + BIG_N - m, suffix, m + 1);

    double best = 1e9;
    for (int rep = 0; rep < 5; rep++) {
        memcpy(s + BIG_N - m, suffix, m + 1);   /* 每次重放被截掉的尾巴 */
        double t0 = now_ms();
        int ret = p3_strip_suffix(s, suffix);
        double dt = now_ms() - t0;
        *hit = ret;
        if (dt < best) best = dt;
    }
    /* 内容核对：只剩前缀，末尾那一个后缀没了 */
    int content_ok = (strlen(s) == (size_t)BIG_N - m);
    free(s);
    if (!content_ok) *hit = 0;
    return best;
}

int main(void) {
    setbuf(stdout, NULL);

    /* 1. 只去掉末尾那一个后缀 */
    expect_strip("suffix at end",            "abctail",             "tail", "abc",   1);
    expect_strip("suffix only once, not end","ABtailCD",            "tail", "ABtailCD", 0);
    expect_strip("suffix 3x, last at end",   "tailMIDtailMIDtail",  "tail", "tailMIDtailMID", 1);
    expect_strip("suffix 3x, last not end",  "tailMIDtailMIDtailX", "tail", "tailMIDtailMIDtailX", 0);
    expect_strip("suffix at start only",     "tailMIDtail",         "tail", "tailMID", 1);
    expect_strip("whole string is suffix",   "tail",                "tail", "",      1);
    expect_strip("suffix longer than string","ab",                  "abcdef", "ab",  0);
    expect_strip("empty string, empty suffix", "",                  "",     "",      1);
    expect_strip("empty string, real suffix",  "",                  "x",    "",      0);

    /* 2. 前缀一个字符不少：长串里把后缀嵌在中间，末尾不匹配 */
    {
        size_t n = 4096, mid = 1000, m = 5;
        char *s = (char *)malloc(n + 1);
        memset(s, 'x', n);
        memcpy(s + mid, "SUFIX", m);
        s[n] = 0;
        char *snap = (char *)malloc(n + 1);
        memcpy(snap, s, n + 1);
        int ret = p3_strip_suffix(s, "SUFIX");
        check(ret == 0 && strcmp(s, snap) == 0,
              "embedded suffix untouched, whole string byte-identical");
        free(snap);
        free(s);
    }

    /* 3. 串里没有该后缀：输出等于原串 */
    {
        const char *in = "no such ending here";
        expect_strip("absent suffix", in, "zzz", in, 0);
    }

    /* 4. 空后缀：输出等于原串 */
    {
        const char *in = "keep me whole";
        expect_strip("empty suffix", in, "", in, 1);
    }

    /* 5. 六千万字符 <= 33 ms */
    {
        int hit = 0;
        double best = time_big(&hit);
        if (best < 0) {
            check(0, "60M allocation");
        } else {
            printf("%-34s best=%.3f ms (SLO <= %.1f ms)\n",
                   "60,000,000 chars", best, SLO_MS);
            check(hit == 1, "60M: suffix hit");
            check(best <= SLO_MS, "60M: <= 33 ms");
        }
    }

    if (failures) {
        printf("\n%d check(s) FAILED\n", failures);
        return 1;
    }
    printf("\nall checks passed\n");
    return 0;
}
