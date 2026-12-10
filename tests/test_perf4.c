/* perf4 正确性测试：边界用例 + 确定性随机对拍（出参版 + 原地版）。 */
#include "perf4.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static int g_fail = 0;

static int is_ws(unsigned char c) {
    return c == ' ' || (unsigned)(c - 9) <= 4;
}

/* 朴素参考实现：收集词段（静态大数组，测试用），按逆序正向拼接。 */
static size_t ref_reverse(const char *s, size_t n, char *out) {
    static size_t st[1 << 18], en[1 << 18];
    size_t nw = 0, i = 0;
    while (i < n) {
        while (i < n && is_ws((unsigned char)s[i])) i++;
        if (i >= n) break;
        st[nw] = i;
        while (i < n && !is_ws((unsigned char)s[i])) i++;
        en[nw] = i;
        nw++;
        if (nw >= (1 << 18)) { fprintf(stderr, "too many words\n"); exit(2); }
    }
    size_t o = 0;
    for (size_t k = nw; k-- > 0;) {
        if (k != nw - 1) out[o++] = ' ';
        memcpy(out + o, s + st[k], en[k] - st[k]);
        o += en[k] - st[k];
    }
    out[o] = '\0';
    return o;
}

static void check_out(const char *tag, const char *s, size_t n) {
    char *exp = malloc(n + 1);
    size_t rl = ref_reverse(s, n, exp);
    char *got = malloc(n + 64);
    size_t gl = p4_reverse_words(s, n, got, n + 1);
    int ok = (gl == rl) && memcmp(got, exp, rl) == 0 && got[gl] == '\0';
    if (!ok) {
        printf("FAIL out[%s] n=%zu gl=%zu rl=%zu\n  exp=[%.100s]\n  got=[%.100s]\n",
               tag, n, gl, rl, exp, got);
        g_fail++;
    }
    free(exp);
    free(got);
}

static void check_inplace(const char *tag, const char *s, size_t n) {
    char *exp = malloc(n + 1);
    size_t rl = ref_reverse(s, n, exp);
    char *buf = malloc(n + 1);
    memcpy(buf, s, n);
    buf[n] = '\0';
    size_t gl = p4_reverse_words_inplace(buf, n);
    int ok = (gl == rl) && memcmp(buf, exp, rl) == 0 && buf[gl] == '\0';
    if (!ok) {
        printf("FAIL inplace[%s] n=%zu gl=%zu rl=%zu\n  exp=[%.100s]\n  got=[%.100s]\n",
               tag, n, gl, rl, exp, buf);
        g_fail++;
    }
    free(exp);
    free(buf);
}

static uint64_t rng = 0x123456789abcdef0ULL;
static uint64_t xr(void) {
    uint64_t x = rng;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    rng = x;
    return x;
}

int main(void) {
    setbuf(stdout, NULL);
    printf("perf4 tier: %s\n", p4_impl_tier());

    const char *edges[] = {
        "", " ", "   ", "\t", "\n", "\r", "\v", "\f",
        "  \t\n\r\v\f  ", "a", "  a  ", "a b", "  a   b  c ",
        "one two three four", "a  b\t c\n d\r", "x", "  x", "x  ",
        "hello world foo bar baz", "\t\t\t", "a\tb\tc",
        "  multiple   spaces   here ", "word",
        "w0 w1 w2 w3 w4 w5 w6 w7 w8 w9",
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa b",
        "a bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb",
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa",
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789",
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef",
        "x"
        "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx",
        "  aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa  "
        " bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb ",
    };
    size_t ne = sizeof(edges) / sizeof(edges[0]);
    for (size_t i = 0; i < ne; i++) {
        size_t n = strlen(edges[i]);
        check_out("edge", edges[i], n);
        check_inplace("edge", edges[i], n);
    }

    /* 随机字节（含全部空白），长度覆盖 0..20000，触发 64 位字/栈阈值边界。 */
    const char alphabet[] = "abcXYZ019  \t\n\r\v\f";
    size_t na = sizeof(alphabet) - 1;
    for (int t = 0; t < 20000; t++) {
        size_t n = (size_t)(xr() % 20001);
        char *s = malloc(n + 1);
        for (size_t i = 0; i < n; i++) s[i] = alphabet[xr() % na];
        s[n] = '\0';
        check_out("rand", s, n);
        check_inplace("rand", s, n);
        free(s);
    }

    /* 结构化多词串：300 / 3000 / 30000 词，规则与不规则长度。 */
    for (int t = 0; t < 200; t++) {
        size_t W = 1 + xr() % 40000;
        unsigned messy = (unsigned)(xr() & 1);
        size_t cap = W * 24 + 64;
        char *s = malloc(cap);
        size_t p = 0;
        const char *seps[] = {" ", "  ", "   ", "\t", " \t ", "\n", "\r\n", "\v\f"};
        if (messy) { const char *pre = "  \t\n "; memcpy(s + p, pre, 5); p += 5; }
        for (size_t i = 0; i < W; i++) {
            char word[40];
            int wl = snprintf(word, sizeof word, "w%05zu", i);
            size_t extra = xr() % 10;
            memcpy(s + p, word, (size_t)wl); p += (size_t)wl;
            for (size_t k = 0; k < extra; k++) s[p++] = (char)('a' + (xr() % 26));
            if (i + 1 < W) {
                const char *sep = messy ? seps[xr() % 8] : " ";
                size_t sl = strlen(sep);
                memcpy(s + p, sep, sl); p += sl;
            }
        }
        if (messy) { const char *suf = " \n\t  \r "; size_t sl = strlen(suf); memcpy(s + p, suf, sl); p += sl; }
        s[p] = '\0';
        check_out("words", s, p);
        check_inplace("words", s, p);
        free(s);
    }

    /* 大串（1MB 级）各跑一次，确认堆位图路径与结果。 */
    for (int t = 0; t < 4; t++) {
        size_t n = 1000000 + (size_t)(xr() % 500000);
        char *s = malloc(n + 1);
        for (size_t i = 0; i < n; i++)
            s[i] = (i % 7 == 0) ? ' ' : (char)('a' + (i * 13 + t) % 26);
        /* 制造一些连续空白与首尾空白 */
        for (size_t i = 10; i < n; i += 997) s[i] = '\t';
        s[0] = ' '; s[n - 1] = '\n';
        check_out("big", s, n);
        check_inplace("big", s, n);
        free(s);
    }

    if (g_fail) {
        printf("perf4 tests FAILED: %d\n", g_fail);
        return 1;
    }
    printf("perf4 tests OK (edges + 20000 random + 200 word-sets + 4 big)\n");
    return 0;
}
