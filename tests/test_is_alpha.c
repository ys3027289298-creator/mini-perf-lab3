/* p3_is_alpha 验收测试：题面五条语义 + 字节级穷举 + 边界长度 + 随机 fuzz。
 * 用法：./test_is_alpha；全部通过退出码 0，否则 1。 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <locale.h>
#include <stdint.h>
#include "perf3.h"

static int g_fails = 0;
static int g_checks = 0;

#define CHECK(cond, ...) do { \
    g_checks++; \
    if (!(cond)) { \
        g_fails++; \
        printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); \
        printf("\n"); \
    } \
} while (0)

/* 与实现无关的逐字节参考：非空且每个字节都是 ASCII A-Z/a-z。 */
static int oracle_alpha(const char *s) {
    size_t n = strlen(s);
    if (n == 0) return 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z'))) return 0;
    }
    return 1;
}

static uint32_t rng_state = 0x12345678u;
static unsigned rnd_byte(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return (unsigned)(rng_state >> 8) & 0xffu;  /* 0..255 */
}

static void test_required_cases(void) {
    /* 题面点名的五样（外加大小写全字母）。 */
    CHECK(p3_is_alpha("abc1def") == 0, "含一个数字应返回不是，got %d", p3_is_alpha("abc1def"));
    CHECK(p3_is_alpha("abc\xc3\xa9" "def") == 0, "含一个两字节 UTF-8 字符(C3 A9)应返回不是");
    CHECK(p3_is_alpha("abc\x81\x40" "def") == 0, "含一个两字节字符(81 40)应返回不是");
    CHECK(p3_is_alpha("abc(\xc3\xa9)") == 0, "含圆括号应返回不是");
    CHECK(p3_is_alpha("abc(def)") == 0, "含圆括号应返回不是");
    CHECK(p3_is_alpha("abcdefghijklmnopqrstuvwxyz") == 1, "全小写字母应返回是");
    CHECK(p3_is_alpha("ABCDEFGHIJKLMNOPQRSTUVWXYZ") == 1, "全大写字母应返回是");
    CHECK(p3_is_alpha("AbCxYz") == 1, "大小写混合应返回是");
    CHECK(p3_is_alpha("") == 0, "空串应返回不是");
    CHECK(p3_is_alpha(NULL) == 0, "NULL 应安全返回不是");
    /* 采样里的原始样本形态。 */
    CHECK(p3_is_alpha("a1") == 0 && p3_is_alpha("1a") == 0 && p3_is_alpha("1") == 0,
          "单个/首尾数字都应返回不是");
    CHECK(p3_is_alpha("\xc3\xa9") == 0, "单独一个两字节字符应返回不是");
    CHECK(p3_is_alpha("(") == 0 && p3_is_alpha(")") == 0, "单独圆括号应返回不是");
}

static void test_exhaustive_bytes(void) {
    char buf[8];
    /* 单字节嵌入 a<c>z：c=1..255 全部覆盖（0 是 NUL，由空串用例覆盖）。 */
    for (int c = 1; c < 256; c++) {
        buf[0] = 'a';
        buf[1] = (char)c;
        buf[2] = 'z';
        buf[3] = '\0';
        int got = p3_is_alpha(buf);
        int want = oracle_alpha(buf);
        CHECK(got == want, "单字节 0x%02X: got %d want %d", c, got, want);
    }
    /* 全部双字节组合（不含 NUL 字节），串长 5，覆盖多字节序列的各种头尾。 */
    char pair[8];
    for (int b1 = 1; b1 < 256; b1++) {
        for (int b2 = 1; b2 < 256; b2++) {
            pair[0] = 'a';
            pair[1] = (char)b1;
            pair[2] = (char)b2;
            pair[3] = 'z';
            pair[4] = '\0';
            int got = p3_is_alpha(pair);
            int want = oracle_alpha(pair);
            if (got != want) {
                CHECK(0, "双字节组合 %02X %02X: got %d want %d", b1, b2, got, want);
                return;
            }
        }
    }
    g_checks++;  /* 65025 组双字节全过 */
}

static void test_length_boundaries(void) {
    enum { MAXN = 10000 };
    static char buf[MAXN + 1];
    static const size_t lens[] = {1, 2, 3, 31, 32, 33, 63, 64, 65, 127, 128, 129, 255, 256, 257, 1000, 9999, 10000};
    for (size_t li = 0; li < sizeof(lens) / sizeof(lens[0]); li++) {
        size_t n = lens[li];
        memset(buf, 'a', n);
        buf[n] = '\0';
        CHECK(p3_is_alpha(buf) == 1, "长度 %zu 全 a 应返回是", n);
        size_t positions[3] = {0, n / 2, n - 1};
        for (int k = 0; k < 3; k++) {
            size_t pos = positions[k];
            buf[pos] = '1';
            CHECK(p3_is_alpha(buf) == 0, "长度 %zu 在位置 %zu 放数字应返回不是", n, pos);
            buf[pos] = (char)0xc3;  /* 多字节首字节 */
            CHECK(p3_is_alpha(buf) == 0, "长度 %zu 在位置 %zu 放 0xC3 应返回不是", n, pos);
            buf[pos] = 'a';
        }
    }
}

static void test_random_fuzz(void) {
    enum { N = 20000 };
    static char buf[512];
    static const char punct[] = "()[]{} ,.;:!?";  /* 13 个标点 */
    for (int t = 0; t < N; t++) {
        size_t n = rnd_byte() % 400;          /* 0..399，含空串 */
        for (size_t i = 0; i < n; i++) {
            unsigned r = rnd_byte();
            /* 偏向字母与题面字符，同时保留大量高字节/标点/数字。 */
            if (r < 120) buf[i] = (char)('a' + rnd_byte() % 26);
            else if (r < 150) buf[i] = (char)('A' + rnd_byte() % 26);
            else if (r < 170) buf[i] = (char)('0' + rnd_byte() % 10);
            else if (r < 190) buf[i] = (char)punct[rnd_byte() % (sizeof(punct) - 1)];
            else buf[i] = (char)(1 + rnd_byte() % 255);
        }
        buf[n] = '\0';
        int got = p3_is_alpha(buf);
        int want = oracle_alpha(buf);
        CHECK(got == want, "fuzz #%d len=%zu: got %d want %d", t, n, got, want);
    }
}

static void test_locale_independence(void) {
    const char *samples[] = {
        "abc1def", "abc\xc3\xa9" "def", "abc(def)", "", "abcXYZ", NULL
    };
    const int wants[] = {0, 0, 0, 0, 1, 0};
    const char *locs[] = {"C", "C.UTF-8", "en_US.UTF-8", "zh_CN.UTF-8", ""};
    for (size_t li = 0; li < sizeof(locs) / sizeof(locs[0]); li++) {
        if (setlocale(LC_ALL, locs[li]) == NULL && locs[li][0] != '\0') continue;
        for (size_t i = 0; i < sizeof(samples) / sizeof(samples[0]); i++) {
            CHECK(p3_is_alpha(samples[i]) == wants[i],
                  "locale=%s 样本 %zu: got %d want %d", setlocale(LC_CTYPE, NULL), i,
                  p3_is_alpha(samples[i]), wants[i]);
        }
    }
    setlocale(LC_ALL, "C");
}

int main(void) {
    setbuf(stdout, NULL);
    test_required_cases();
    test_exhaustive_bytes();
    test_length_boundaries();
    test_random_fuzz();
    test_locale_independence();
    if (g_fails == 0) {
        printf("ALL p3_is_alpha TESTS PASSED (%d checks, 65025 two-byte pairs, 20000 fuzz)\n", g_checks);
        return 0;
    }
    printf("p3_is_alpha TESTS FAILED: %d / %d checks\n", g_fails, g_checks);
    return 1;
}
