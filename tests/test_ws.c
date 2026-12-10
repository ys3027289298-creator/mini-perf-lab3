/*
 * 空白压缩 C ABI 单元测试：
 *   - 题面三个极端：1200 混合串（由 Python 侧做全量等价，这里抽测）、
 *     全空白 -> 空串、无空白 -> 原样；
 *   - 首尾空白一起去掉、内部任意空白 run 折成一个空格；
 *   - 长度显式 _n / NUL 版 / 原地版三个入口结果一致；
 *   - 内核账本每次调用记一次；
 *   - 与一个用 <ctype.h> isspace 写的独立朴素参考在随机串上逐字节一致。
 *
 * 构建：make test-ws
 */
#include "perf3.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

/* 确定性 LCG，供测试语料生成（跨函数共用一个状态）。 */
static unsigned g_rng_state = 20261211u;
static unsigned rnd31(void) {
    g_rng_state = g_rng_state * 1103515245u + 12345u;
    return (g_rng_state >> 16) & 0x7fff;
}

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); failures++; } \
} while (0)

/* 独立朴素参考：逐字符 + isspace，懒补分隔，语义与快内核相同。 */
static size_t ref_compress(const char *s, size_t n, char *out) {
    size_t k = 0;
    int run_open = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (isspace(c)) {
            run_open = 1;
        } else {
            if (run_open && k > 0) out[k++] = ' ';
            run_open = 0;
            out[k++] = (char)c;
        }
    }
    out[k] = 0;
    return k;
}

static void check_vec(const char *src, const char *expect) {
    size_t n = strlen(src);
    char out[512];
    size_t k = p3_ws_compress_n(src, n, out, sizeof out);
    CHECK(k == strlen(expect), "length mismatch");
    CHECK(strcmp(out, expect) == 0, "output mismatch");
    CHECK(out[k] == 0, "NUL termination");

    char out2[512];
    size_t k2 = p3_ws_compress(src, out2, sizeof out2);
    CHECK(k2 == k && strcmp(out2, expect) == 0, "p3_ws_compress NUL entry mismatch");

    char inplace[512];
    memcpy(inplace, src, n + 1);
    size_t k3 = p3_ws_compress_inplace(inplace);
    CHECK(k3 == k && strcmp(inplace, expect) == 0, "inplace entry mismatch");

    char norm[512];
    memcpy(norm, src, n + 1);
    p3_normalize_space(norm);
    CHECK(strcmp(norm, expect) == 0, "p3_normalize_space mismatch");
}

int main(void) {
    setbuf(stdout, NULL);

    check_vec("", "");
    check_vec("   ", "");
    check_vec("\t\n\r\v\f ", "");
    check_vec("abc", "abc");
    check_vec("   hello", "hello");
    check_vec("hello   ", "hello");
    check_vec("  a   b  c ", "a b c");
    check_vec("a\t\nb\r\v\f", "a b");
    check_vec("x\ry", "x y");
    check_vec("  one\ttwo\nthree  ", "one two three");
    /* 非 ASCII 字节（UTF-8 续字节 >= 0x80）必须原样保留，不被当空白 */
    check_vec("  \xc3\xa9\xc3\xa8  ", "\xc3\xa9\xc3\xa8");

    /* 1200 字符锚点规模抽测：确定性混合语料与朴素参考一致 */
    enum { N = 1200 };
    static char big[N + 1];
    static char got[N + 1];
    static char want[N + 1];
    static const char ws[] = " \t\n\r\v\f";
    size_t i = 0;
    while (i < N) {
        size_t w = 2 + rnd31() % 7;
        for (size_t j = 0; j < w && i < N; j++) big[i++] = (char)('a' + rnd31() % 26);
        size_t run = 1 + rnd31() % 4;
        for (size_t j = 0; j < run && i < N; j++) big[i++] = ws[rnd31() % 6];
    }
    big[N] = 0;
    size_t kw = ref_compress(big, N, want);
    size_t kg = p3_ws_compress_n(big, N, got, sizeof got);
    CHECK(kg == kw && memcmp(got, want, kw + 1) == 0, "1200 mixed corpus vs reference");

    /* 随机长串（含全空白/无空白片段）多轮 */
    for (int round = 0; round < 20; round++) {
        size_t n = 1 + (size_t)(rnd31() % 32768);
        char *s = (char *)malloc(n + 1);
        char *a = (char *)malloc(n + 1);
        char *b = (char *)malloc(n + 1);
        if (!s || !a || !b) { printf("oom\n"); return 2; }
        for (size_t j = 0; j < n; j++) {
            unsigned x = rnd31() % 100;
            if (x < 20) s[j] = ws[rnd31() % 6];
            else if (x < 40) s[j] = (char)('a' + rnd31() % 26);
            else s[j] = (char)(rnd31() & 0xff);
        }
        s[n] = 0;
        size_t ka = ref_compress(s, n, a);
        size_t kb = p3_ws_compress_n(s, n, b, n + 1);
        CHECK(ka == kb && memcmp(a, b, ka + 1) == 0, "random long corpus mismatch");
        free(s); free(a); free(b);
    }

    /* 内核账本：一次 _n 调用 == calls 1，字节数记账正确 */
    p3_ws_stats_reset();
    unsigned long long c0, ib0, ob0;
    p3_ws_stats_get(&c0, &ib0, &ob0);
    CHECK(c0 == 0 && ib0 == 0 && ob0 == 0, "stats reset");
    char z[64];
    size_t k = p3_ws_compress_n("  a b  ", 7, z, sizeof z);
    p3_ws_stats_get(&c0, &ib0, &ob0);
    CHECK(c0 == 1, "calls should be 1 per string");
    CHECK(ib0 == 7, "in_bytes should be n");
    CHECK(ob0 == k && k == 3, "out_bytes should equal result length");
    /* 再调一次原地入口，账本累加到 2 */
    char zz[] = " x ";
    p3_ws_compress_inplace(zz);
    p3_ws_stats_get(&c0, &ib0, &ob0);
    CHECK(c0 == 2, "second call counted");

    /* 防御性入参不崩溃 */
    CHECK(p3_ws_compress_n(NULL, 4, z, sizeof z) == 0, "null s");
    CHECK(p3_ws_compress_n("abc", 3, NULL, 8) == 0, "null out");
    CHECK(p3_ws_compress_n("abc", 3, z, 0) == 0, "cap zero");
    CHECK(p3_ws_compress_inplace(NULL) == 0, "null inplace");

    if (failures) {
        printf("test_ws: %d FAILURE(S)\n", failures);
        return 1;
    }
    printf("test_ws: ALL PASS (vectors, 1200 corpus, 20 random rounds, stats, guards)\n");
    return 0;
}
