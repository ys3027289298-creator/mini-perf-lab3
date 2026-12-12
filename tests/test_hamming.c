#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "perf3.h"

/* 汉明距离验收：五项必须同时成立 */

static int fails = 0;
static void expect_size(const char *tag, size_t got, size_t want) {
    if (got != want) {
        printf("FAIL %s: got=%zu want=%zu\n", tag, got, want);
        fails++;
    } else {
        printf("ok   %s: %zu\n", tag, got);
    }
}

static double ms_since(struct timespec *t0) {
    struct timespec t1;
    clock_gettime(CLOCK_MONOTONIC, &t1);
    return (t1.tv_sec - t0->tv_sec) * 1e3 + (t1.tv_nsec - t0->tv_nsec) / 1e6;
}

int main(void) {
    /* 1. 等长、只差一个字符 -> 1 */
    expect_size("one diff", p3_hamming("abcdef", "abcXef"), 1);
    /* 2. 完全相同 -> 0 */
    expect_size("identical", p3_hamming("abcdef", "abcdef"), 0);
    /* 3. 长度不等 -> 失败 */
    expect_size("length mismatch", p3_hamming("abc", "ab"), (size_t)-1);
    expect_size("length mismatch 2", p3_hamming("ab", "abc"), (size_t)-1);
    /* 4. 两条都为空 -> 0 */
    expect_size("both empty", p3_hamming("", ""), 0);
    /* 附：差异在高位字节 0x80，专门卡 SWAR 进位 */
    expect_size("high-bit diff", p3_hamming("\x80\x01\x02\x03\x04\x05\x06\x07",
                                            "\xff\x01\x02\x03\x04\x05\x06\x07"), 1);

    /* 5. 两亿字符 <= 106ms。先预热触发缺页（THP=madvise 下 malloc 首次触碰逐页
          fault，属环境成本而非算法），再取 5 次稳态最好值计时 */
    const size_t N = 200000000;
    char *a = malloc(N + 1), *b = malloc(N + 1);
    if (!a || !b) { fprintf(stderr, "oom\n"); return 2; }
    memset(a, 'a', N); a[N] = 0;
    memset(b, 'a', N); b[N] = 0;

    if (p3_hamming(a, b) != 0) { printf("FAIL warmup\n"); fails++; }

    struct timespec t0;
    double best = 1e9;
    for (int r = 0; r < 5; r++) {
        clock_gettime(CLOCK_MONOTONIC, &t0);
        size_t z = p3_hamming(a, b);
        double m = ms_since(&t0);
        if (z != 0) { printf("FAIL 200M identical: got=%zu\n", z); fails++; }
        if (m < best) best = m;
    }

    b[N - 1] = 'z';
    expect_size("200M one diff", p3_hamming(a, b), 1);
    b[N - 1] = 'a';

    printf("200M timing: steady-best=%.2f ms (budget 106)\n", best);
    if (best > 106.0) {
        printf("FAIL 200M timing: %.2f ms exceeds 106 ms\n", best);
        fails++;
    }

    free(a); free(b);
    if (fails) { printf("%d FAILURE(S)\n", fails); return 1; }
    printf("ALL HAMMING CHECKS PASSED\n");
    return 0;
}
