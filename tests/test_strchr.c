/*
 * test_strchr.c —— p3_strchr（字符首次出现位置，字节口径）专项验收。
 *
 * 题面五条硬判据，一条一个断言组：
 *   C1 返回位置上的字节就是目标字符；
 *   C2 该位置之前没有目标字符（第一次，不是最后一次）；
 *   C3 字符不在串里时返回 -1（空串、NULL 同样）；
 *   C4 含两字节字符时返回值按字节算（UTF-8 两字节字符、GBK 两字节
 *      汉字都测），不按字符序号；
 *   C5 八千万字节规模单次扫描 <= 43 ms（报告 11 个样本的
 *      best/median/max，best 与 median 都过门禁才退出 0）。
 *
 * 另有 20 万组随机缓冲与独立朴素参考扫描的差分，覆盖重复次数、
 * 高位字节、c==0、长度 0..256 等边界。
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <stdint.h>
#include "perf3.h"

static int g_fail = 0;
static int g_checks = 0;

static void check(int ok, const char *name) {
    g_checks++;
    if (ok) {
        printf("ok    %s\n", name);
    } else {
        g_fail++;
        printf("FAIL  %s\n", name);
    }
}

/* 独立 oracle：不看 p3_strchr 的实现，老老实实从左扫第一趟。 */
static long ref_first(const unsigned char *s, size_t n, unsigned char c) {
    for (size_t i = 0; i < n; i++)
        if (s[i] == c) return (long)i;
    return -1;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1.0e6;
}

static int dbl_cmp(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

#define BIG_N 80000000UL
#define SLO_MS 43.0
#define ROUNDS 11
#define WARMUP 2

/* 规模正确性 + 计时。返回 0 表示计时门禁通过。 */
static int bench_layout(const char *name, char *buf, int c, long expect) {
    /* 正确性：每次调用的返回值都必须是约定的第一次位置。 */
    for (int w = 0; w < WARMUP; w++) {
        long r = p3_strchr(buf, c);
        if (r != expect) {
            printf("FAIL  %s warmup ret=%ld expect=%ld\n", name, r, expect);
            g_fail++;
            return 1;
        }
    }

    double samples[ROUNDS];
    long ret = -999;
    for (int r = 0; r < ROUNDS; r++) {
        double t0 = now_ms();
        ret = p3_strchr(buf, c);
        double t1 = now_ms();
        samples[r] = t1 - t0;
    }
    if (ret != expect) {
        printf("FAIL  %s measured ret=%ld expect=%ld\n", name, ret, expect);
        g_fail++;
        return 1;
    }
    /* C1/C2 的大规模版本：落点就是目标，且它之前整段没有目标。 */
    if (expect >= 0) {
        if ((unsigned char)buf[expect] != (unsigned char)c) {
            printf("FAIL  %s C1: buf[%ld]=0x%02x != c=0x%02x\n",
                   name, expect, (unsigned char)buf[expect], (unsigned char)c);
            g_fail++;
            return 1;
        }
        if (memchr(buf, c, (size_t)expect) != NULL) {
            printf("FAIL  %s C2: 目标在 %ld 之前还出现过\n", name, expect);
            g_fail++;
            return 1;
        }
    } else {
        if (memchr(buf, c, strlen(buf)) != NULL) {
            printf("FAIL  %s C3: 期望 -1，但缓冲里其实有目标\n", name);
            g_fail++;
            return 1;
        }
    }

    double sorted[ROUNDS];
    memcpy(sorted, samples, sizeof samples);
    qsort(sorted, ROUNDS, sizeof(double), dbl_cmp);
    double best = sorted[0], median = sorted[ROUNDS / 2], worst = sorted[ROUNDS - 1];
    printf("STRCHRBENCH %-8s n=%lu best=%.3f median=%.3f max=%.3f ms slo=%.1f samples=",
           name, (unsigned long)BIG_N, best, median, worst, SLO_MS);
    for (int r = 0; r < ROUNDS; r++) printf("%.2f%s", samples[r], r + 1 == ROUNDS ? "\n" : ",");
    fflush(stdout);

    int gate = (best <= SLO_MS && median <= SLO_MS);
    printf("%s    80M %-8s best=%.2f median=%.2f max=%.2f <= %.1f ms\n",
           gate ? "ok  " : "FAIL", name, best, median, worst, SLO_MS);
    if (!gate) g_fail++;
    return gate ? 0 : 1;
}

int main(void) {
    setbuf(stdout, NULL);

    /* ---------- 题面采样点名的形态 ---------- */
    /* 只出现一次：对。 */
    check(p3_strchr("hello world", 'o') == 4, "single occurrence -> its index (hello[4]=o)");
    check(p3_strchr("hello", 'h') == 0, "single occurrence at start -> 0");
    check(p3_strchr("hello", 'o') == 4 && "hello"[4] == 'o', "C1 落点字符正确");

    /* 出现三次：必须给第一次（采样里坏实现给的是最后一次）。 */
    const char *three = "abxcdxefxgh"; /* x 在 2 / 5 / 8 */
    int r3 = p3_strchr(three, 'x');
    check(r3 == 2, "three occurrences -> first index 2 (not last 8)");
    check(r3 >= 0 && three[r3] == 'x', "C1 三次用例落点是 x");
    int prior_ok = 1;
    for (int i = 0; i < r3; i++) if (three[i] == 'x') prior_ok = 0;
    check(prior_ok, "C2 三次用例返回位置之前没有 x");

    char rep[] = "zzz"; /* 三个连续目标，第一次在 0 */
    check(p3_strchr(rep, 'z') == 0, "three adjacent occurrences -> 0");

    /* 不在串里：必须 -1（采样里坏实现给的是串长）。 */
    check(p3_strchr("hello", 'z') == -1, "absent -> -1 (not strlen)");
    check(p3_strchr("", 'a') == -1, "empty string -> -1");
    check(p3_strchr("", 0) == -1, "empty string searching NUL -> -1");
    check(p3_strchr("abc", 0) == -1, "content has no embedded NUL; c=0 -> -1");
    check(p3_strchr(NULL, 'a') == -1, "NULL s -> -1 (no crash)");

    /* 高位字节：按无符号字节比较。 */
    unsigned char hi[] = {0x41, 0xFF, 0x42, 0xFF, 0x00};
    check(p3_strchr((char *)hi, 0xFF) == 1, "high byte 0xFF first at byte 1");
    check(p3_strchr((char *)hi, 0xFE) == -1, "high byte absent -> -1");

    /* ---------- C4：两字节字符，位置按字节算 ---------- */
    /* "ééx"：é 的 UTF-8 是 C3 A9（两字节），两个 é 占 4 字节，
       'x' 的字节偏移是 4；它的 Unicode 字符序号是 2 —— 正好差 2，
       对应采样到的“位置与字符序号差了两个”。 */
    unsigned char utf8_2[] = {0xC3, 0xA9, 0xC3, 0xA9, 'x', 0x00};
    int ru = p3_strchr((char *)utf8_2, 'x');
    check(ru == 4, "UTF-8 two-byte chars x2: ascii target byte offset 4 (char ordinal 2)");
    check(ru >= 0 && utf8_2[ru] == 'x', "C1 UTF-8 用例落点是 x");
    check(memchr(utf8_2, 'x', (size_t)ru) == NULL, "C2 UTF-8 用例之前没有 x");

    /* 一个两字节字符 + 目标：字节偏移 2（字符序号 1，差 1）。 */
    unsigned char utf8_1[] = {0xC3, 0xA9, 'a', 0x00};
    check(p3_strchr((char *)utf8_1, 'a') == 2, "UTF-8 one two-byte char: target byte offset 2");

    /* GBK/GB2312 里汉字是两字节：“中文x” = D6 D0 CE C4 78。 */
    unsigned char gbk[] = {0xD6, 0xD0, 0xCE, 0xC4, 'x', 0x00};
    int rg = p3_strchr((char *)gbk, 'x');
    check(rg == 4, "GBK two-byte Han chars x2: target byte offset 4");
    check(rg >= 0 && gbk[rg] == 'x', "C1 GBK 用例落点是 x");

    /* 目标本身是两字节序列的首字节时，字节扫描给首字节偏移。 */
    check(p3_strchr((char *)utf8_2, (int)0xC3) == 0, "search lead byte 0xC3 -> offset 0");
    check(p3_strchr((char *)utf8_2, (int)0xA9) == 1, "search continuation byte 0xA9 -> offset 1 (byte semantics)");

    /* ---------- 20 万组随机差分 ---------- */
    unsigned seed = 20261212u;
    int fuzz_bad = 0;
    for (int t = 0; t < 200000; t++) {
        size_t n = (size_t)(rand_r(&seed) % 257);
        unsigned char buf[258];
        for (size_t i = 0; i < n; i++) buf[i] = (unsigned char)(1 + rand_r(&seed) % 255);
        buf[n] = 0;
        unsigned c = (unsigned)(rand_r(&seed) % 256);
        long want = ref_first(buf, n, c);
        long got = p3_strchr((char *)buf, (int)c);
        if (got != want) {
            if (fuzz_bad < 5)
                printf("FAIL  fuzz #%d n=%zu c=0x%02x got=%ld want=%ld\n", t, n, c, got, want);
            fuzz_bad++;
        }
    }
    check(fuzz_bad == 0, "200000 random buffers differential vs naive reference");

    /* ---------- C5：八千万规模 + 43 ms 门禁 ---------- */
    char *big = (char *)malloc((size_t)BIG_N + 1);
    if (!big) {
        printf("FAIL  cannot allocate 80MB\n");
        return 1;
    }

    memset(big, 'a', (size_t)BIG_N);
    big[BIG_N] = 0;
    big[BIG_N - 1] = 'z'; /* 目标在最后：整趟扫描 */
    bench_layout("tail", big, 'z', (long)BIG_N - 1);

    memset(big, 'a', (size_t)BIG_N); /* 目标不存在：两趟 libc 扫描的上界场景 */
    bench_layout("absent", big, 'z', -1);

    memset(big, 'a', (size_t)BIG_N);
    big[0] = 'z'; /* 目标在最前：立即返回 */
    bench_layout("head", big, 'z', 0);

    /* 整串由两字节序列 C3 A9 铺满（80M 字节 = 4000 万个两字节字符），
       末尾把最后一个续字节改成 'z'。 */
    for (unsigned long i = 0; i < BIG_N; i += 2) {
        big[i] = (char)0xC3;
        big[i + 1] = (char)0xA9;
    }
    big[BIG_N - 1] = 'z';
    bench_layout("mb2", big, 'z', (long)BIG_N - 1);

    free(big);

    printf("\n%d checks, %d failures\n", g_checks, g_fail);
    if (g_fail == 0) {
        printf("all checks passed\n");
        return 0;
    }
    printf("STRCHR TEST FAILED\n");
    return 1;
}
