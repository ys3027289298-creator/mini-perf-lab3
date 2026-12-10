#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <time.h>
#include "perf3.h"

/* 递归回溯基准 p3_glob_match_rec 与线性实现 p3_glob_match 的穷举等价测试。 */

static long checks = 0;

static void expect_eq(const char *s, const char *pat) {
    int a = p3_glob_match(s, pat);
    int b = p3_glob_match_rec(s, pat);
    checks++;
    if (a != b) {
        printf("MISMATCH s=[%s] pat=[%s] fast=%d rec=%d\n", s, pat, a, b);
        exit(1);
    }
}

static void expect(const char *s, const char *pat, int want) {
    int got = p3_glob_match(s, pat);
    checks++;
    if (got != want) {
        printf("FAIL s=[%s] pat=[%s] got=%d want=%d\n", s, pat, got, want);
        exit(1);
    }
    expect_eq(s, pat);
}

/* 生成字母表 {0,1} 上长度 n 的所有串 */
static void all_strings(int n, char *buf, int pos, const char *pats, long np) {
    if (pos == n) {
        buf[pos] = 0;
        for (long i = 0; i < np; i++) expect_eq(buf, pats + i * (n + 2));
        return;
    }
    buf[pos] = '0'; all_strings(n, buf, pos + 1, pats, np);
    buf[pos] = '1'; all_strings(n, buf, pos + 1, pats, np);
}

/* 生成字母表 {0,1,*,?} 上长度 1..n 的所有模式 */
static long all_patterns(int n, char *pats, long cap) {
    static const char A[] = {'0', '1', '*', '?'};
    long cnt = 0;
    for (int len = 1; len <= n; len++) {
        long total = 1L << (2 * len);   /* 4^len */
        for (long code = 0; code < total; code++) {
            if (cnt >= cap) { printf("pattern buffer full\n"); exit(1); }
            char *p = pats + cnt * (n + 2);
            long x = code;
            for (int k = 0; k < len; k++) { p[k] = A[x & 3]; x >>= 2; }
            p[len] = 0;
            cnt++;
        }
    }
    return cnt;
}

int main(void) {
    setbuf(stdout, NULL);

    /* 1. 空模式只匹配空串 */
    expect("", "", 1);
    expect("a", "", 0);
    expect("ab", "", 0);

    /* 2. 固定用例（含锚点、连续星号、?、不匹配） */
    expect("", "*", 1);
    expect("abc", "*", 1);
    expect("abc", "abc", 1);
    expect("abd", "abc", 0);
    expect("abc", "a?c", 1);
    expect("axc", "a?c", 1);
    expect("ac", "a?c", 0);
    expect("abc", "a*", 1);
    expect("abc", "*c", 1);
    expect("abc", "*b*", 1);
    expect("axbxc", "a*b*c", 1);
    expect("abc", "a*b*c", 1);
    expect("axxx", "a*b*c", 0);
    expect("abc", "**a**b**c**", 1);
    expect("", "***", 1);
    expect("a", "***a***", 1);
    expect("ba", "***a***", 1);
    expect("ab", "***a***", 1);   /* 等价 *a*：含 a 即可 */
    expect("xb", "***a***", 0);
    expect("ab", "***a", 0);      /* 等价 *a：必须以 a 结尾，含前导连续星号 */
    expect("ba", "***a", 1);
    expect("ab", "a***", 1);      /* 等价 a*：必须以 a 开头 */
    expect("ax", "a***", 1);
    expect("xb", "a***", 0);
    expect("hello world", "h*o*d", 1);
    expect("hello world", "h*x*d", 0);
    expect("abcdef", "a?c*f", 1);
    expect("abcdef", "a?c*x", 0);
    expect("aaa", "a*a", 1);
    expect("aa", "a*a", 1);
    expect("a", "a*a", 0);

    /* 3. 穷举：长度 0..6 的全部 {0,1} 串 × 长度 1..6 的全部模式 */
    enum { N = 6 };
    long cap = 0;
    for (int len = 1; len <= N; len++) cap += 1L << (2 * len);
    char *pats = malloc((size_t)cap * (N + 2));
    char buf[N + 1];
    long np = all_patterns(N, pats, cap);
    for (int n = 0; n <= N; n++)
        all_strings(n, buf, 0, pats, np);
    free(pats);

    /* 4. 大串：n=10000，含 5 星号，线性实现必须秒回且与递归同结果（短模式递归安全） */
    size_t big = 10000;
    char *s = malloc(big + 1);
    memset(s, 'a', big);
    s[big] = 0;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int r1 = p3_glob_match(s, "*a*a*a*a*a*");
    clock_gettime(CLOCK_MONOTONIC, &t1);
    int r2 = p3_glob_match_rec(s, "*a*a*a*a*a*");
    if (r1 != r2) { printf("BIG MISMATCH %d %d\n", r1, r2); return 1; }
    if (!r1) { printf("BIG expected match\n"); return 1; }
    double us = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
    if (us > 1000.0) { printf("BIG too slow: %.1f us\n", us); return 1; }

    /* 难例：长字面段 + 尾部失配，检验不退回二次扫描 */
    memcpy(s + big - 8, "zzzzzzzz", 8);
    const char *hard = "*aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaX";
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int h1 = p3_glob_match(s, hard);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    int h2 = p3_glob_match_rec(s, hard);
    if (h1 != h2) { printf("HARD MISMATCH %d %d\n", h1, h2); return 1; }
    double hus = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
    if (hus > 1000.0) { printf("HARD too slow: %.1f us\n", hus); return 1; }
    free(s);

    printf("all glob tests passed (%ld checks, big=%.1fus hard=%.1fus)\n",
           checks, us, hus);
    return 0;
}
