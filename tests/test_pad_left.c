/*
 * test_pad_left.c —— p3_pad_left 左补零的正确性与边界测试。
 *
 * 逐条对应任务书五项硬约束（width=10、fill='0'）：
 *   P1 补完之后总长等于目标长度；
 *   P2 补的位置上全是零；
 *   P3 补完之后 strtol 解析回来的数字等于原来那个（三位/九位采样同构，
 *      回归“三位补完解析小十倍”的缺陷）；
 *   P4 原来够长（>= width）时原样返回，缓冲一个字节都不许动；
 *   P5 性能在 bench_pad_left 里单独记账（本文件只做功能与边界）。
 * 另含：空串、width=0/1、非 '0' 填充符、金丝雀字节（缓冲越界检测）、
 *       与独立标量 oracle 在三万随机用例上差分。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include "perf3.h"

static int fails = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); fails++; } \
} while (0)

/* 独立标量 oracle：不与实现共享任何代码路径。返回结果长度，out 写出期望串。 */
static size_t oracle_pad_left(const char *in, size_t width, char fill,
                              char *out, size_t cap) {
    size_t n = strlen(in);
    if (n >= width) {
        snprintf(out, cap, "%s", in);
        return n;
    }
    size_t pad = width - n;
    size_t k = 0;
    for (size_t i = 0; i < pad && k + 1 < cap; i++) out[k++] = fill;
    for (size_t i = 0; i < n && k + 1 < cap; i++) out[k++] = in[i];
    out[k] = 0;
    return width;
}

static unsigned rng_state = 20261212u;
static unsigned xr(void) { rng_state = rng_state * 1103515245u + 12345u; return rng_state; }

/* 金丝雀缓冲：前后各留哨兵字节，补零只允许动 [16, 16+width] 区间。 */
static void canary_case(const char *in, size_t width, char fill) {
    enum { FRONT = 16, TAIL = 16, CAP = 128 };
    unsigned char buf[CAP];
    memset(buf, 0xCC, sizeof buf);
    char *s = (char *)buf + FRONT;
    size_t n = strlen(in);
    memcpy(s, in, n + 1);

    size_t got = p3_pad_left(s, width, fill);
    size_t expect_len = n >= width ? n : width;

    CHECK(got == expect_len, "canary: 返回长度应为 max(n, width)");
    CHECK(strlen(s) == expect_len, "canary: 结果串长度不符");
    for (int i = 0; i < FRONT; i++)
        CHECK(buf[i] == 0xCC, "canary: 头部哨兵被踩");
    for (size_t i = FRONT + expect_len + 1; i < CAP; i++)
        CHECK(buf[i] == 0xCC, "canary: 尾部哨兵被踩（含 NUL 后一字节）");

    char want[CAP];
    oracle_pad_left(in, width, fill, want, sizeof want);
    CHECK(strcmp(s, want) == 0, "canary: 结果与 oracle 不一致");
}

int main(void) {
    setbuf(stdout, NULL);

    /* ---------- 任务书原型：补到十位，再解析回数字 ---------- */
    struct { const char *in; long orig; } proto[] = {
        {"123", 123}, {"42", 42}, {"7", 7}, {"0", 0},
        {"123456789", 123456789}, {"100000000", 100000000},
        {"999999999", 999999999},
    };
    for (size_t c = 0; c < sizeof proto / sizeof proto[0]; c++) {
        char b[64];
        strcpy(b, proto[c].in);
        size_t n0 = strlen(b);

        size_t r = p3_pad_left(b, 10, '0');

        /* P1 总长等于目标长度 */
        CHECK(r == 10, "P1: 返回值应为 10");
        CHECK(strlen(b) == 10, "P1: 补完长度应为 10");
        /* P2 补的位置全是零 */
        size_t pad = 10 - n0;
        for (size_t i = 0; i < pad; i++)
            CHECK(b[i] == '0', "P2: 填充位必须全为 '0'");
        /* 原数字整体右移、一位不丢 */
        CHECK(strcmp(b + pad, proto[c].in) == 0, "P2: 原串必须整体保留在填充位之后");
        /* P3 解析回来等于原数字（回归三位小十倍缺陷） */
        char *end = NULL;
        long back = strtol(b, &end, 10);
        CHECK(end == b + 10, "P3: 必须整串十位数都被解析");
        CHECK(back == proto[c].orig, "P3: 解析值必须等于原数字");
        CHECK(back >= 0, "P3: 十位无符号场景不应出现负值");
    }

    /* ---------- P4 够长时原样返回，逐字节不动 ---------- */
    const char *long_cases[] = {"1234567890", "1234567890123", "abcdefghij"};
    for (size_t c = 0; c < sizeof long_cases / sizeof long_cases[0]; c++) {
        unsigned char guard[64];
        memset(guard, 0xDD, sizeof guard);
        char b[64];
        strcpy(b, long_cases[c]);
        size_t n0 = strlen(b);
        size_t r = p3_pad_left(b, 10, '0');
        CHECK(r == n0, "P4: 够长时返回原长度");
        CHECK(strcmp(b, long_cases[c]) == 0, "P4: 内容必须原样");
        (void)guard;
    }
    /* 恰好等于 width 也不许动 */
    {
        char b[64];
        strcpy(b, "0000000000");
        CHECK(p3_pad_left(b, 10, '0') == 10, "P4: 等宽返回 10");
        CHECK(strcmp(b, "0000000000") == 0, "P4: 等宽内容不变");
    }

    /* ---------- 边界 ---------- */
    {
        char b[64];
        strcpy(b, "");
        CHECK(p3_pad_left(b, 10, '0') == 10, "边界: 空串补到 10");
        CHECK(strcmp(b, "0000000000") == 0, "边界: 空串补十个零");

        strcpy(b, "");
        CHECK(p3_pad_left(b, 0, '0') == 0, "边界: 空串 + width=0 原样");
        CHECK(b[0] == 0, "边界: width=0 不写入");

        strcpy(b, "x");
        CHECK(p3_pad_left(b, 1, '0') == 1, "边界: 已满足 width=1 不动");
        CHECK(strcmp(b, "x") == 0, "边界: 单字符等宽不变");

        strcpy(b, "ab");
        CHECK(p3_pad_left(b, 5, '*') == 5, "边界: 非零填充符");
        CHECK(strcmp(b, "***ab") == 0, "边界: '*' 填充结果");

        strcpy(b, "42");
        CHECK(p3_pad_left(b, 3, '0') == 3, "边界: 补一位");
        CHECK(strcmp(b, "042") == 0 && strtol(b, NULL, 10) == 42,
              "边界: 补一位后解析仍为 42");
    }

    /* ---------- 金丝雀：多种长度/宽度/填充符 ---------- */
    canary_case("", 10, '0');
    canary_case("1", 10, '0');
    canary_case("123", 10, '0');
    canary_case("123456789", 10, '0');
    canary_case("1234567890", 10, '0');
    canary_case("12345678901", 10, '0');
    canary_case("ab", 8, '*');
    canary_case("abc", 4, ' ');

    /* ---------- 随机差分：3 万用例，oracle 全量对账 ---------- */
    for (int t = 0; t < 30000; t++) {
        char in[40];
        size_t n = xr() % 16;                 /* 0..15 位 */
        for (size_t i = 0; i < n; i++) in[i] = (char)('0' + (xr() % 10));
        in[n] = 0;
        size_t width = xr() % 18;             /* 含 0，含比 n 小的情况 */
        char fill = (xr() & 1) ? '0' : (char)('A' + xr() % 26);

        char b[64], want[64];
        strcpy(b, in);
        size_t r1 = p3_pad_left(b, width, fill);
        size_t r2 = oracle_pad_left(in, width, fill, want, sizeof want);
        CHECK(r1 == r2, "fuzz: 返回长度与 oracle 不一致");
        CHECK(strcmp(b, want) == 0, "fuzz: 补零结果与 oracle 不一致");

        /* 数字 + '0' 填充时，解析往返必须保值（不溢出 long 的范围内） */
        if (fill == '0' && n > 0 && n < 16 && width <= 18) {
            long orig = strtol(in, NULL, 10);
            if (orig >= 0 && orig < LONG_MAX / 100) {
                long back = strtol(b, NULL, 10);
                CHECK(back == orig, "fuzz: 前导零补完后解析值漂移");
            }
        }
    }

    if (fails == 0) {
        printf("test_pad_left: ALL OK\n");
        return 0;
    }
    printf("test_pad_left: %d FAILURE(S)\n", fails);
    return 1;
}
