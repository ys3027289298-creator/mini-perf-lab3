/*
 * p3_unescape_html 五实体还原内核的 C 侧验收：
 *   - 题面五个实体各自还原成原字符：&amp; &lt; &gt; &quot; &#39;
 *   - 等价写法（&apos; / &#x27; / 数字引用）与未知序列原样保留
 *   - 与独立参考实现逐字节一致（固定向量 + 小字母表全穷举 + 确定性 fuzz）
 *   - p3_unescape_html_n / len_n / ABI p3_unescape_html / legacy 一致
 *   - 与独立五实体转义参考做往返
 *   - 长度函数、精确容量、cap 截断与 NUL 结尾安全、UTF-8 透传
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

/* ---------------- 独立参考实现（不看 src/unescape_html.c） ---------------- */

typedef struct { const char *ent; unsigned char ch; } ref_ent_t;

static const ref_ent_t REF_ENTS[] = {
    { "&amp;",  '&'  },
    { "&lt;",   '<'  },
    { "&gt;",   '>'  },
    { "&quot;", '"'  },
    { "&#39;",  '\'' },
    { "&apos;", '\'' },
    { "&#x27;", '\'' },
    { "&#X27;", '\'' },
    { "&#38;",  '&'  },
    { "&#60;",  '<'  },
    { "&#62;",  '>'  },
    { "&#34;",  '"'  },
    { "&#x26;", '&'  }, { "&#X26;", '&'  },
    { "&#x3c;", '<'  }, { "&#X3C;", '<'  },
    { "&#x3e;", '>'  }, { "&#X3E;", '>'  },
    { "&#x22;", '"'  }, { "&#X22;", '"'  },
};
#define REF_NENT (sizeof(REF_ENTS) / sizeof(REF_ENTS[0]))

/* 单遍扫描参考解码器；返回输出长度（不含 NUL）。 */
static size_t ref_unescape(const char *s, size_t n, char *out)
{
    size_t k = 0, i = 0;
    while (i < n) {
        if (s[i] != '&') { out[k++] = s[i++]; continue; }
        int hit = 0;
        for (size_t t = 0; t < REF_NENT; t++) {
            size_t l = strlen(REF_ENTS[t].ent);
            if (i + l <= n && memcmp(s + i, REF_ENTS[t].ent, l) == 0) {
                out[k++] = (char)REF_ENTS[t].ch;
                i += l;
                hit = 1;
                break;
            }
        }
        if (!hit) out[k++] = s[i++];
    }
    out[k] = 0;
    return k;
}

/* 五实体转义参考（与题面前端上报的编码方向互逆），用于往返。 */
static size_t ref_escape_five(const char *s, size_t n, char *out, size_t cap)
{
    static const struct { unsigned char c; const char *e; } m[] = {
        { '&', "&amp;" }, { '<', "&lt;" }, { '>', "&gt;" },
        { '"', "&quot;" }, { '\'', "&#39;" }
    };
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        const char *e = NULL;
        for (size_t t = 0; t < 5; t++)
            if (s[i] == m[t].c) { e = m[t].e; break; }
        if (e) {
            size_t l = strlen(e);
            if (k + l >= cap) break;
            memcpy(out + k, e, l); k += l;
        } else if (k + 1 < cap) {
            out[k++] = s[i];
        }
    }
    if (cap) out[k] = 0;
    return k;
}

/* ---------------- 固定向量 ---------------- */

static void check_fixed(void)
{
    struct { const char *in; const char *want; } cases[] = {
        { "", "" },
        { "abc", "abc" },
        { "no entity here", "no entity here" },
        /* 题面五个实体逐个 */
        { "&amp;",  "&" },
        { "&lt;",   "<" },
        { "&gt;",   ">" },
        { "&quot;", "\"" },
        { "&#39;",  "'" },
        /* 五个连起来 */
        { "&amp;&lt;&gt;&quot;&#39;", "&<>\"'" },
        /* 题面采样风格串 */
        { "ab&amp;cd&lt;ef&gt;g&quot;h&#39;i", "ab&cd<ef>g\"h'i" },
        { "<script&gt;alert(1)&lt;/script&gt;", "<script>alert(1)</script>" },
        { "he said &quot;hi&quot; &amp; bye", "he said \"hi\" & bye" },
        { "a=1&amp;b=2&#39;x&#39;", "a=1&b=2'x'" },
        /* 等价写法 */
        { "&apos;", "'" },
        { "it&#x27;s", "it's" },
        { "&#X27;", "'" },
        { "&#38;&#60;&#62;&#34;", "&<>\"" },
        { "&#x26;&#x3c;&#x3e;&#x22;", "&<>\"" },
        /* 未知 / 残缺实体必须原样保留 */
        { "&notanentity;", "&notanentity;" },
        { "&amp", "&amp" },          /* 缺分号：不是实体 */
        { "&lt", "&lt" },
        { "&#39", "&#39" },
        { "&;", "&;" },
        { "&&amp;", "&&" },           /* 第一个 & 后紧跟 & 不构成实体；第二个 &amp; 还原 */
        { "&amp;lt;", "&lt;" },       /* 单遍、不递归：只还原一层 */
        { "a & b &amp; c", "a & b & c" },
        /* UTF-8 多字节原样透传（标题 = E6 A0 87 E9 A2 98；emoji 😀 = F0 9F 98 80） */
        { "\xe6\xa0\x87\xe9\xa2\x98 &amp; \xf0\x9f\x98\x80",
          "\xe6\xa0\x87\xe9\xa2\x98 & \xf0\x9f\x98\x80" },
    };
    char out[4096], ref[4096], leg[4096];
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const char *in = cases[i].in;
        size_t n = strlen(in);
        size_t want_n = strlen(cases[i].want);

        size_t ln = p3_unescape_html_len_n(in, n);
        CHECK(ln == want_n, "len_n[%zu] in=[%s] ln=%zu want=%zu", i, in, ln, want_n);
        CHECK((p3_unescape_html_has_n(in, n) != 0) == (ln < n), "has_n[%zu]", i);

        size_t gn = p3_unescape_html_n(in, n, out, sizeof out);
        CHECK(gn == want_n && memcmp(out, cases[i].want, want_n + 1) == 0,
              "n[%zu] in=[%s] got=[%s] want=[%s]", i, in, out, cases[i].want);

        size_t ga = p3_unescape_html(in, out, sizeof out);
        CHECK(ga == want_n && strcmp(out, cases[i].want) == 0,
              "abi[%zu] got=[%s] want=[%s]", i, out, cases[i].want);

        /* 精确容量缓冲（need+1） */
        char *eb = malloc(ln + 1);
        CHECK(eb != NULL, "malloc exact");
        size_t ge = p3_unescape_html_n(in, n, eb, ln + 1);
        CHECK(ge == ln && memcmp(eb, cases[i].want, ln + 1) == 0,
              "exact[%zu] got=[%s]", i, eb);
        free(eb);

        /* 独立参考一致 */
        size_t rn = ref_unescape(in, n, ref);
        CHECK(rn == gn && memcmp(ref, out, gn + 1) == 0,
              "ref[%zu] ref=[%s] got=[%s]", i, ref, out);

        /* legacy 四实体：对只含四实体（无 &#39;/apos/数字引用）的用例应一致 */
        if (strstr(in, "&#39;") == NULL && strstr(in, "&apos;") == NULL &&
            strstr(in, "&#x") == NULL && strstr(in, "&#X") == NULL &&
            strstr(in, "&#3") == NULL && strstr(in, "&#6") == NULL) {
            size_t gl = p3_unescape_html_legacy(in, leg, sizeof leg);
            /* legacy 不认识 &quot;? 认识。它认识四个命名实体；
               对纯四实体用例结果必须与新内核相同。 */
            CHECK(gl == gn && memcmp(leg, out, gn + 1) == 0,
                  "legacy[%zu] leg=[%s] new=[%s]", i, leg, out);
        }
    }

    printf("fixed / five entities / aliases / utf8: %s\n", failures ? "FAIL" : "PASS");
}

/* ---------------- 小字母表全穷举（与独立参考对账） ---------------- */

static void check_exhaustive(void)
{
    /* 字母表覆盖普通字节、'&'、实体片段字符与分号；长度 0..6。 */
    const char alpha[] = { 'a', 'b', '&', ';', '#', '3', '9', 'l', 't', 'q', 'o', 'x', '\'', '"', '<', '>' };
    int na = (int)sizeof(alpha);
    char in[16], want[128], got[128];
    long total = 0;
    for (int len = 0; len <= 6; len++) {
        long combos = 1;
        for (int i = 0; i < len; i++) combos *= na;
        for (long code = 0; code < combos; code++) {
            long c = code;
            for (int i = 0; i < len; i++) { in[i] = alpha[c % na]; c /= na; }
            in[len] = 0;
            size_t n = (size_t)len;
            size_t wn = ref_unescape(in, n, want);
            size_t ln = p3_unescape_html_len_n(in, n);
            CHECK(ln == wn, "exh len=%d code=%ld ln=%zu ref=%zu in=[%s]",
                  len, code, ln, wn, in);
            size_t gn = p3_unescape_html_n(in, n, got, sizeof got);
            CHECK(gn == wn && memcmp(got, want, wn + 1) == 0,
                  "exh in=[%s] got=[%s] want=[%s]", in, got, want);
            total++;
        }
    }
    printf("exhaustive len0..6 over %d-alphabet (%ld strings): %s\n",
           na, total, failures ? "FAIL" : "PASS");
}

/* ---------------- 确定性 fuzz + 往返 ---------------- */

static uint64_t rng_state = 0x9e3779b97f4a7c15ULL;
static uint32_t rnd(void)
{
    uint64_t x = rng_state;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    rng_state = x;
    return (uint32_t)(x >> 32);
}

static void check_fuzz_roundtrip(void)
{
    const char alpha[] = {
        'a', 'z', '0', ' ', '.', '_', '-', '&', ';', '#',
        '3', '9', '6', '0', '2', '4', '8', 'l', 't', 'g', 'q', 'o', 'p', 'x', 'X',
        '\'', '"', '<', '>',
        (char)0xe6, (char)0xa0, (char)0x87, (char)0xf0, (char)0x9f, (char)0x98, (char)0x80
    };
    int na = (int)sizeof(alpha);
    size_t cap = 300000;
    char *in = malloc(cap);
    char *want = malloc(cap);
    char *got = malloc(cap);
    char *esc = malloc(cap * 2);
    char *back = malloc(cap);
    CHECK(in && want && got && esc && back, "fuzz buffers");
    for (int t = 0; t < 4000; t++) {
        size_t n = rnd() % 4000;
        for (size_t i = 0; i < n; i++) in[i] = alpha[rnd() % na];
        in[n] = 0;

        size_t wn = ref_unescape(in, n, want);
        size_t ln = p3_unescape_html_len_n(in, n);
        CHECK(ln == wn, "fuzz len t=%d n=%zu ln=%zu ref=%zu", t, n, ln, wn);
        size_t gn = p3_unescape_html_n(in, n, got, cap);
        CHECK(gn == wn && memcmp(got, want, wn + 1) == 0,
              "fuzz unescape t=%d n=%zu in=[%.80s]", t, n, in);
        size_t ga = p3_unescape_html(in, got, cap);
        CHECK(ga == wn && memcmp(got, want, wn + 1) == 0, "fuzz abi t=%d", t);

        /* 往返：把（可能含任意字节的）输入先按五实体转义，再还原必须回到输入。
           注意只对纯 ASCII 输入做严格往返（UTF-8 字节不被转义器改动，也可往返，
           但转义缓冲按 6x 上界足够；这里统一做）。 */
        int ascii = 1;
        for (size_t i = 0; i < n; i++) if ((unsigned char)in[i] >= 0x80) { ascii = 0; break; }
        if (ascii) {
            size_t en = ref_escape_five(in, n, esc, cap * 2);
            size_t bn = p3_unescape_html(esc, back, cap);
            CHECK(bn == n && memcmp(back, in, n) == 0 && back[n] == 0,
                  "roundtrip t=%d n=%zu esc=[%.120s]", t, n, esc);
            /* 再与独立参考解码器对账 */
            size_t rn = ref_unescape(esc, en, back);
            CHECK(rn == n && memcmp(back, in, n) == 0, "ref roundtrip t=%d", t);
        }
    }
    free(in); free(want); free(got); free(esc); free(back);
    printf("fuzz 4000 random strings + five-entity roundtrip: %s\n",
           failures ? "FAIL" : "PASS");
}

/* ---------------- cap / 截断安全 ---------------- */

static void check_cap(void)
{
    const char *s = "a&amp;b&#39;c"; /* 输入 12，完整还原 "a&b'c" 长度 5 */
    char buf[32];
    size_t full = p3_unescape_html_len_n(s, strlen(s));
    CHECK(full == 5, "cap probe need=%zu", full);
    for (size_t cap = 1; cap <= 12; cap++) {
        memset(buf, 0x7f, sizeof buf);
        size_t r = p3_unescape_html(s, buf, cap);
        CHECK(r <= cap, "cap=%zu ret=%zu > cap", cap, r);
        if (cap <= full)
            CHECK(buf[cap - 1] == 0, "cap=%zu truncated NUL missing", cap);
        else
            CHECK(r == full && buf[full] == 0, "cap=%zu full r=%zu", cap, r);
        CHECK(buf[sizeof buf - 1] == 0x7f, "cap=%zu overflow sentinel", cap);
    }
    size_t r0 = p3_unescape_html(s, buf, 0);
    CHECK(r0 == full, "cap0 length probe got %zu want %zu", r0, full);

    /* _n 路径在契约容量（need+1）下精确 */
    char exact[8];
    size_t rn = p3_unescape_html_n(s, strlen(s), exact, full + 1);
    CHECK(rn == 5 && strcmp(exact, "a&b'c") == 0, "exact cap got=[%s]", exact);
    printf("cap / truncation safety: %s\n", failures ? "FAIL" : "PASS");
}

int main(void)
{
    setbuf(stdout, NULL);
    check_fixed();
    check_exhaustive();
    check_fuzz_roundtrip();
    check_cap();
    if (failures) {
        printf("\nTEST_UNESCAPE FAILED: %d check(s)\n", failures);
        return 1;
    }
    printf("\nTEST_UNESCAPE ALL PASS\n");
    return 0;
}
