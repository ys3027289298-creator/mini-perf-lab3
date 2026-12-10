/*
 * p3_escape_html 快路径 C 侧验收：
 *   - 四个特殊字符各自映射到对应实体
 *   - 无特殊字符原样（等长且逐字节相同）
 *   - 与独立参考实现逐字节一致（长度 0..4 全穷举 + 确定性 fuzz）
 *   - p3_escape_html_n / p3_escape_html / legacy 三者一致
 *   - 与 p3_unescape_html 往返还原
 *   - 长度函数、cap 截断与 NUL 结尾安全
 * 任何断言失败打印 FAIL 并以非零退出。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "perf3.h"

static int failures = 0;

#define CHECK(cond, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); failures++; } \
} while (0)

/* 独立参考实现：不看 src/escape_html.c 的任何逻辑。 */
static size_t ref_escape(const char *s, size_t n, char *out) {
    static const struct { char c; const char *e; } m[] = {
        {'&', "&amp;"}, {'<', "&lt;"}, {'>', "&gt;"}, {'"', "&quot;"}
    };
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        const char *e = NULL;
        for (size_t t = 0; t < 4; t++)
            if (s[i] == m[t].c) { e = m[t].e; break; }
        if (e) { size_t l = strlen(e); memcpy(out + k, e, l); k += l; }
        else out[k++] = s[i];
    }
    out[k] = 0;
    return k;
}

static void check_fixed(void) {
    struct { const char *in; const char *want; } cases[] = {
        { "", "" },
        { "abc", "abc" },
        { "&", "&amp;" },
        { "<", "&lt;" },
        { ">", "&gt;" },
        { "\"", "&quot;" },
        { "&<>\"", "&amp;&lt;&gt;&quot;" },
        { "a&b<c>d\"e", "a&amp;b&lt;c&gt;d&quot;e" },
        { "<script>alert(1)</script>",
          "&lt;script&gt;alert(1)&lt;/script&gt;" },
        { "a=1&b=2", "a=1&amp;b=2" },
        { "he said \"hi\"", "he said &quot;hi&quot;" },
        /* UTF-8 多字节序列必须原样透传（“标题” = E6 A087 E9 A298） */
        { "\xe6\xa0\x87\xe9\xa2\x98 & x",
          "\xe6\xa0\x87\xe9\xa2\x98 &amp; x" },
    };
    char out[4096], ref[4096], back[4096];
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const char *in = cases[i].in;
        size_t n = strlen(in);
        size_t got = p3_escape_html(in, out, sizeof out);
        CHECK(strcmp(out, cases[i].want) == 0,
              "fixed[%zu] got [%s] want [%s]", i, out, cases[i].want);
        CHECK(got == strlen(cases[i].want), "fixed[%zu] len %zu", i, got);

        size_t ln = p3_escape_html_len_n(in, n);
        CHECK(ln == strlen(cases[i].want), "len_n[%zu] %zu want %zu", i, ln, strlen(cases[i].want));
        CHECK((p3_escape_html_has_n(in, n) != 0) == (strchr(in, '&') || strchr(in, '<') ||
                                                     strchr(in, '>') || strchr(in, '"')),
              "has_n[%zu]", i);

        /* 精确容量的 _n 路径 */
        char *exact = malloc(ln + 1);
        size_t gn = p3_escape_html_n(in, n, exact, ln + 1);
        CHECK(gn == ln && strcmp(exact, cases[i].want) == 0, "n exact[%zu]", i);
        free(exact);

        /* 与 legacy 一致 */
        size_t gl = p3_escape_html_legacy(in, ref, sizeof ref);
        CHECK(gl == got && strcmp(ref, out) == 0, "legacy[%zu]", i);

        /* 往返：转义结果再 unescape 必须回到原串 */
        size_t ub = p3_unescape_html(out, back, sizeof back);
        CHECK(ub == n && memcmp(back, in, n) == 0 && back[n] == 0,
              "roundtrip[%zu] got [%s]", i, back);
        (void)ref_escape; (void)ref;
    }
    printf("fixed entity / utf8 / roundtrip: %s\n", failures ? "FAIL" : "PASS");
}

static void check_exhaustive(void) {
    const char alpha[] = { 'a', 'b', '&', '<', '>', '"' };
    int na = (int)(sizeof alpha);
    char in[8], want[64], got[64], leg[64];
    long total = 0;
    for (int len = 0; len <= 4; len++) {
        long combos = 1;
        for (int i = 0; i < len; i++) combos *= na;
        for (long code = 0; code < combos; code++) {
            long c = code;
            for (int i = 0; i < len; i++) { in[i] = alpha[c % na]; c /= na; }
            in[len] = 0;
            size_t wn = ref_escape(in, (size_t)len, want);
            size_t gn = p3_escape_html_n(in, (size_t)len, got, sizeof got);
            size_t gl = p3_escape_html_legacy(in, leg, sizeof leg);
            CHECK(gn == wn && memcmp(got, want, wn + 1) == 0,
                  "exhaustive in=[%s] got=[%s] want=[%s]", in, got, want);
            CHECK(gl == gn && memcmp(leg, got, gn + 1) == 0,
                  "exhaustive legacy in=[%s]", in);
            total++;
        }
    }
    printf("exhaustive len0..4 over 6-alphabet (%ld strings): %s\n",
           total, failures ? "FAIL" : "PASS");
}

static uint64_t rng_state = 0x123456789abcdef0ULL;
static uint32_t rnd(void) {
    uint64_t x = rng_state;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    rng_state = x;
    return (uint32_t)(x >> 32);
}

static void check_fuzz(void) {
    const char alpha[] = { 'a', 'z', '0', ' ', '&', '<', '>', '"', '\'',
                           (char)0xe6, (char)0xa0, (char)0x87 };
    int na = (int)sizeof alpha;
    char *in = malloc(200000 + 1);
    char *want = malloc(200000 * 6 + 1);
    char *got = malloc(200000 * 6 + 1);
    char *back = malloc(200000 + 1);
    CHECK(in && want && got && back, "fuzz buffers");
    for (int t = 0; t < 3000; t++) {
        size_t n = (size_t)(rnd() % 5000);
        for (size_t i = 0; i < n; i++) in[i] = alpha[rnd() % na];
        in[n] = 0;
        size_t wn = ref_escape(in, n, want);
        size_t ln = p3_escape_html_len_n(in, n);
        CHECK(ln == wn, "fuzz len t=%d n=%zu ln=%zu ref=%zu", t, n, ln, wn);
        size_t gn = p3_escape_html_n(in, n, got, 200000 * 6 + 1);
        CHECK(gn == wn && memcmp(got, want, wn + 1) == 0,
              "fuzz escape t=%d n=%zu", t, n);
        /* ABI 入口（大缓冲） */
        size_t ga = p3_escape_html(in, got, 200000 * 6 + 1);
        CHECK(ga == wn && memcmp(got, want, wn + 1) == 0, "fuzz abi t=%d", t);
        /* 往返 */
        size_t ub = p3_unescape_html(got, back, 200000 + 1);
        CHECK(ub == n && memcmp(back, in, n) == 0, "fuzz roundtrip t=%d n=%zu", t, n);
    }
    free(in); free(want); free(got); free(back);
    printf("fuzz 3000 random strings + roundtrip: %s\n", failures ? "FAIL" : "PASS");
}

static void check_cap(void) {
    /* 小 cap：旧 ABI 必须安全截断、始终 NUL 结尾，绝不越界。 */
    const char *s = "a&b<c>d\"e"; /* 转义长 24 */
    char buf[32];
    for (size_t cap = 1; cap <= 30; cap++) {
        memset(buf, 0x7f, sizeof buf);
        size_t r = p3_escape_html(s, buf, cap);
        CHECK(r <= cap, "cap=%zu ret=%zu > cap", cap, r);
        if (cap <= 24)
            /* 容量不足以容纳完整结果：走截断路径，NUL 必须落在最后一格 */
            CHECK(buf[cap - 1] == 0, "cap=%zu truncated NUL missing", cap);
        else
            /* 容量足够：完整结果 24 字节，NUL 在下标 24 */
            CHECK(r == 24 && buf[24] == 0, "cap=%zu full path r=%zu", cap, r);
        /* 哨兵字节未被越界写（所有写都在 [0,cap) 内，cap<=30 < 32） */
        CHECK(buf[sizeof buf - 1] == 0x7f, "cap=%zu overflow sentinel", cap);
    }
    /* cap=0 不写 */
    size_t r0 = p3_escape_html(s, buf, 0);
    CHECK(r0 == 24, "cap0 length probe got %zu", r0);
    printf("cap / truncation safety: %s\n", failures ? "FAIL" : "PASS");
}

int main(void) {
    setbuf(stdout, NULL);
    check_fixed();
    check_exhaustive();
    check_fuzz();
    check_cap();
    if (failures) {
        printf("\nTEST_ESCAPE FAILED: %d check(s)\n", failures);
        return 1;
    }
    printf("\nTEST_ESCAPE ALL PASS\n");
    return 0;
}
