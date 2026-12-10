/*
 * test_numcheck.c —— numcheck 快核的 C 侧断言与差分测试。
 *
 * 覆盖：
 *  - 题面点名用例：带正负号 / 恰好一个小数点判真；空串 / 带字母判假；
 *  - 形态标签与原因标签；
 *  - 300 万条随机串（含任意字节、长度 0..90）与仓库旧 p3_is_number
 *    及内部富扫描结论三方逐字节对账；
 *  - 批量分行（LF / CRLF / 空行 / 结尾无换行 / cap 截断）与统计恒等式。
 * 任一断言失败以非零退出码结束（make test 会因此失败）。
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "perf3.h"
#include "numcheck.h"

static int g_fail = 0;
static int g_checks = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_fail++; printf("  FAIL %s (%s:%d)\n", msg, __FILE__, __LINE__); } \
} while (0)

static uint32_t rng = 2463534242u;
static uint32_t rnd(void) { rng = rng * 1664525u + 1013904223u; return rng; }

struct vec { const char *s; int expect; uint8_t label; };

static void test_named_cases(void) {
    printf("[1] 题面点名用例与标签\n");
    struct vec vs[] = {
        {"",            0, NC_REASON_EMPTY},
        {"+",           0, NC_REASON_BARE_SIGN},
        {"-",           0, NC_REASON_BARE_SIGN},
        {".",           0, NC_REASON_BAD_CHAR},
        {"1",           1, NC_SHAPE_INT},
        {"123456789012345678901234567890123456789012345678901234567890", 1, NC_SHAPE_INT},
        {"+123",        1, NC_SHAPE_SIGNED_INT},
        {"-456",        1, NC_SHAPE_SIGNED_INT},
        {"+0",          1, NC_SHAPE_SIGNED_INT},
        {"-0",          1, NC_SHAPE_SIGNED_INT},
        {"3.14",        1, NC_SHAPE_DECIMAL},
        {"0.0",         1, NC_SHAPE_DECIMAL},
        {"1.",          1, NC_SHAPE_DECIMAL},
        {".5",          1, NC_SHAPE_DECIMAL},
        {"+3.14",       1, NC_SHAPE_SIGNED_DECIMAL},
        {"-3.14",       1, NC_SHAPE_SIGNED_DECIMAL},
        {"+.5",         1, NC_SHAPE_SIGNED_DECIMAL},
        {"-.5",         1, NC_SHAPE_SIGNED_DECIMAL},
        {"+1.",         1, NC_SHAPE_SIGNED_DECIMAL},
        {"-1.",         1, NC_SHAPE_SIGNED_DECIMAL},
        {"1.2.3",       0, NC_REASON_MULTI_DOT},
        {"1..2",        0, NC_REASON_MULTI_DOT},
        {"..",          0, NC_REASON_MULTI_DOT},
        {"abc",         0, NC_REASON_LETTER},
        {"1a",          0, NC_REASON_LETTER},
        {"a1",          0, NC_REASON_LETTER},
        {"1e3",         0, NC_REASON_LETTER},
        {"NaN",         0, NC_REASON_LETTER},
        {"Infinity",    0, NC_REASON_LETTER},
        {"0x1F",        0, NC_REASON_LETTER},
        {" 12",         0, NC_REASON_WHITESPACE},
        {"12 ",         0, NC_REASON_WHITESPACE},
        {"1\t2",        0, NC_REASON_WHITESPACE},
        {"--1",         0, NC_REASON_SIGN_POSITION},
        {"+-1",         0, NC_REASON_SIGN_POSITION},
        {"1-2",         0, NC_REASON_SIGN_POSITION},
        {"+1-",         0, NC_REASON_SIGN_POSITION},
        {"#1",          0, NC_REASON_BAD_CHAR},
        {"1_000",       0, NC_REASON_BAD_CHAR},
    };
    size_t n = sizeof(vs) / sizeof(vs[0]);
    for (size_t i = 0; i < n; i++) {
        size_t len = strlen(vs[i].s);
        int got = nc_is_number_n(vs[i].s, len);
        int got_c = nc_is_number(vs[i].s);
        uint8_t label = 0xFF;
        int rich = nc_scan_record(vs[i].s, len, &label);
        char msg[160];
        snprintf(msg, sizeof msg, "case [%s] verdict=%d expect=%d", vs[i].s, got, vs[i].expect);
        CHECK(got == vs[i].expect, msg);
        CHECK(got_c == vs[i].expect, "cstr wrapper agrees");
        CHECK(rich == vs[i].expect, "rich scan verdict agrees");
        snprintf(msg, sizeof msg, "case [%s] label=%u expect=%u", vs[i].s, label, vs[i].label);
        CHECK(label == vs[i].label, msg);
        /* 与仓库旧判定同口径 */
        CHECK(p3_is_number(vs[i].s) == vs[i].expect, "p3_is_number same verdict");
    }
    printf("    %zu 条显式用例（每条 4 项断言）\n", n);
}

static void test_random_differential(void) {
    printf("[2] 随机串三方差分（nc 快核 / rich / p3_is_number）\n");
    enum { FUZZ = 3000000 };
    static char buf[160];
    static const char alphabet[] = "0123456789.+-abcABC \t\r"; /* 22 字符 */
    int mism = 0;
    for (int t = 0; t < FUZZ; t++) {
        size_t n = rnd() % 96;
        int mode = rnd() % 4;
        for (size_t i = 0; i < n; i++) {
            switch (mode) {
                case 0: buf[i] = (char)(1 + rnd() % 255); break;      /* 任意非 NUL 字节 */
                case 1: buf[i] = alphabet[rnd() % (sizeof(alphabet) - 1)]; break;
                case 2: buf[i] = "0123456789."[rnd() % 11]; break;
                default: buf[i] = (rnd() % 10 == 0)
                                      ? (char)(0x80 + rnd() % 128)
                                      : "0123456789.+-"[rnd() % 13];
            }
        }
        buf[n] = '\0';
        int fast = nc_is_number_n(buf, n);
        int old  = p3_is_number(buf);
        uint8_t label;
        int rich = nc_scan_record(buf, n, &label);
        if (fast != old || fast != rich) {
            mism++;
            if (mism <= 10) {
                printf("  MISMATCH t=%d n=%zu fast=%d old=%d rich=%d label=%u bytes=",
                       t, n, fast, old, rich, label);
                for (size_t i = 0; i < n; i++) printf("%02x ", (unsigned char)buf[i]);
                printf("\n");
            }
        }
    }
    CHECK(mism == 0, "3M random strings all agree with p3_is_number");
    /* 显式内嵌 NUL：长度版本把 NUL 当非法字节，不截断 */
    const char embed[] = {'1', '2', '\0', '3', '4'};
    CHECK(nc_is_number_n(embed, 5) == 0, "embedded NUL -> false (length-explicit)");
    CHECK(nc_is_number_n(embed, 2) == 1, "prefix '12' with explicit len 2 -> true");
    printf("    %d 条随机串 + 内嵌 NUL 用例，mismatch=%d\n", FUZZ, mism);
}

static void test_batch_lines(void) {
    printf("[3] 批量分行 / 标签 / 统计恒等式\n");
    /* 构造：LF、CRLF、空行（含连续空行）、60 字符行、结尾无换行、cap 截断 */
    const char *text =
        "123456789012345678901234567890123456789012345678901234567890\n" /* 1 int60 */
        "-12345678901234567890123456789012345678901234567890123456789\n" /* 2 signed int60 */
        "3.14\r\n"                                                  /* 3 decimal CRLF */
        "\n"                                                        /* 4 empty */
        "abc123\n"                                                  /* 5 letter */
        "1.2.3\n"                                                   /* 6 multi dot */
        "\n"                                                        /* 7 empty */
        "+.5\n"                                                     /* 8 signed decimal */
        "#123";                                                     /* 9 无结尾换行，非法字符 */
    size_t len = strlen(text);
    enum { N = 9 };
    uint8_t verd[N], lab[N];
    nc_stats_t st;
    nc_stats_init(&st);
    size_t n = nc_classify_lines_ex(text, len, verd, lab, N, &st);
    CHECK(n == N, "9 lines parsed");
    const char *expect_lines[N] = {
        "12345678901234567890123456789012345678901234567890123456789",
        "-12345678901234567890123456789012345678901234567890123456789",
        "3.14", "", "abc123", "1.2.3", "", "+.5", "#123"
    };
    int expect_v[N] = {1, 1, 1, 0, 0, 0, 0, 1, 0};
    uint8_t expect_l[N] = {
        NC_SHAPE_INT, NC_SHAPE_SIGNED_INT, NC_SHAPE_DECIMAL,
        NC_REASON_EMPTY, NC_REASON_LETTER, NC_REASON_MULTI_DOT,
        NC_REASON_EMPTY, NC_SHAPE_SIGNED_DECIMAL, NC_REASON_BAD_CHAR
    };
    /* 用切行偏移逐行核对（这里直接用期望切片长度） */
    for (int i = 0; i < N; i++) {
        size_t el = strlen(expect_lines[i]);
        CHECK(verd[i] == (uint8_t)expect_v[i], "batch verdict matches oracle");
        CHECK(lab[i] == expect_l[i], "batch label matches");
        CHECK(verd[i] == (uint8_t)nc_is_number_n(expect_lines[i], el),
              "batch verdict == lean core on slice");
    }
    CHECK(st.records == N, "stats.records=9");
    CHECK(st.valid == 4, "stats.valid=4 (int/sint/dec/sdec)");
    CHECK(st.invalid == 5, "stats.invalid=5");
    CHECK(st.empty == 2, "stats.empty=2");
    CHECK(st.shape[NC_SHAPE_INT] == 1, "shape int=1");
    CHECK(st.shape[NC_SHAPE_SIGNED_INT] == 1, "shape signed_int=1");
    CHECK(st.shape[NC_SHAPE_DECIMAL] == 1, "shape decimal=1");
    CHECK(st.shape[NC_SHAPE_SIGNED_DECIMAL] == 1, "shape signed_decimal=1");
    CHECK(st.reason[NC_REASON_EMPTY - 10] == 2, "reason empty=2");
    CHECK(st.reason[NC_REASON_LETTER - 10] == 1, "reason letter=1");
    CHECK(st.reason[NC_REASON_MULTI_DOT - 10] == 1, "reason multi_dot=1");
    CHECK(st.reason[NC_REASON_BAD_CHAR - 10] == 1, "reason bad=1 (tail)");
    CHECK(st.signed_cnt == 2, "signed records=2");
    CHECK(st.dot_cnt == 3, "dot records=3 (3.14 / 1.2.3 / +.5)");
    CHECK(st.max_len == 60, "max_len=60");
    /* 恒等式：各桶之和 == 总数 */
    size_t shape_sum = 0, reason_sum = 0;
    for (int i = 1; i <= 4; i++) shape_sum += st.shape[i];
    for (int i = 0; i < 7; i++) reason_sum += st.reason[i];
    CHECK(shape_sum + reason_sum == st.records, "shape+reason buckets reconcile");
    CHECK(st.valid == shape_sum && st.invalid == reason_sum, "valid/invalid equal bucket sums");

    /* cap 截断：cap=3 只处理前 3 条 */
    nc_stats_t st2; nc_stats_init(&st2);
    uint8_t v3[3];
    size_t n3 = nc_classify_lines_ex(text, len, v3, NULL, 3, &st2);
    CHECK(n3 == 3 && st2.records == 3 && st2.valid == 3, "cap=3 processes first 3 valid lines");

    /* 公共快批入口（本机分发到 AVX2 单遍内核）：与 _ex 逐条对账 */
    uint8_t vfast[N], vfast2[N];
    nc_stats_t stf; nc_stats_init(&stf);
    size_t nf = nc_classify_lines(text, len, vfast, N, &stf);
    CHECK(nf == N, "fast batch parses 9 lines");
    for (int i = 0; i < N; i++)
        CHECK(vfast[i] == (uint8_t)expect_v[i], "fast batch verdict matches oracle");
    CHECK(stf.records == N && stf.valid == 4 && stf.invalid == 5 && stf.empty == 2,
          "fast batch basic stats reconcile");
    CHECK(nc_classify_lines(text, len, vfast2, N, NULL) == N, "fast batch stats=NULL");
    for (int i = 0; i < N; i++)
        CHECK(vfast2[i] == (uint8_t)expect_v[i], "fast batch no-stats verdicts");

    /* 空缓冲 / NULL 安全 */
    CHECK(nc_classify_lines("", 0, NULL, 0, NULL) == 0, "empty buffer -> 0 records");
    CHECK(nc_classify_lines_ex(NULL, 10, NULL, NULL, 10, NULL) == 0, "NULL buf -> 0");

    /* 只有一个换行的文件 = 一条空记录（终止符语义） */
    nc_stats_t st3; nc_stats_init(&st3);
    uint8_t ve[1];
    size_t ne = nc_classify_lines_ex("\n", 1, ve, NULL, 1, &st3);
    CHECK(ne == 1 && ve[0] == 0 && st3.empty == 1, "single LF is one empty record");
}

static void test_batch_random(void) {
    printf("[4] 随机批量：AVX 单遍快批 vs 标量富批 20 万条逐条对账\n");
    enum { NL = 200000 };
    size_t cap = (size_t)NL * 92 + 64;
    char *buf = (char *)malloc(cap);
    uint8_t *vf = (uint8_t *)malloc(NL + 1), *ve = (uint8_t *)malloc(NL + 1);
    uint8_t *lab = (uint8_t *)malloc(NL + 1);
    static const char alpha[] = "0123456789.+-abcABC \t,#@\x80\xff";
    size_t alen = strlen(alpha);
    size_t len = 0;
    int records = 0;
    for (int k = 0; k < NL; k++) {
        size_t ln = rnd() % 91; /* 0..90，跨越 32/64 向量边界 */
        for (size_t j = 0; j < ln; j++) {
            int mode = rnd() % 3;
            if (mode == 0) {
                buf[len++] = alpha[rnd() % alen];
            } else if (mode == 1) {
                unsigned c;
                do { c = (unsigned)(1 + rnd() % 255); } while (c == '\n' || c == '\r');
                buf[len++] = (char)c;
            } else {
                buf[len++] = "0123456789.+-"[rnd() % 13];
            }
        }
        buf[len++] = '\n'; /* 内容不含 \n/\r，记录数严格 == NL */
        records++;
    }
    nc_stats_t s1, s2;
    nc_stats_init(&s1); nc_stats_init(&s2);
    size_t nf = nc_classify_lines(buf, len, vf, (size_t)records + 1, &s1);
    size_t ne = nc_classify_lines_ex(buf, len, ve, lab, (size_t)records + 1, &s2);
    CHECK(nf == (size_t)records && ne == (size_t)records, "random batch record count == NL");
    int mism = 0;
    for (int i = 0; i < records; i++) {
        if (vf[i] != ve[i]) {
            mism++;
            if (mism <= 5) printf("  BATCH MISMATCH line=%d fast=%d rich=%d\n", i, vf[i], ve[i]);
        }
    }
    CHECK(mism == 0, "200k random batch verdicts AVX-fused == scalar-rich");
    CHECK(s1.records == s2.records && s1.valid == s2.valid &&
          s1.invalid == s2.invalid && s1.empty == s2.empty &&
          s1.max_len == s2.max_len, "random batch basic stats agree");
    printf("    %d 条随机行（长度 0..90、含高字节），mismatch=%d，"
           "valid fast=%zu rich=%zu，max_len=%zu\n",
           NL, mism, s1.valid, s2.valid, s1.max_len);
    free(buf); free(vf); free(ve); free(lab);
}

int main(void) {
    setbuf(stdout, NULL);
    printf("== test_numcheck ==\n");
    test_named_cases();
    test_random_differential();
    test_batch_lines();
    test_batch_random();
    printf("== %d checks, %d failures ==\n", g_checks, g_fail);
    if (g_fail) {
        printf("TEST_NUMCHECK FAILED\n");
        return 1;
    }
    printf("TEST_NUMCHECK OK\n");
    return 0;
}
