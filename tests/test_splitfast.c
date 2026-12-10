/*
 * test_splitfast.c —— splitfast 语义/所有权/规模的 C 侧断言测试。
 *
 * 对照基准是本文件内一个独立的朴素参考切分（逐段 malloc，语义同
 * Python bytes.split(sep)：空段保留、长度显式、二进制安全），
 * 与被测的三条路径（scan_ends / cut_blob / split_owned）逐段对拍。
 * 退出码 0 全过，非 0 有失败。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "splitfast.h"

static long g_checks = 0;
static long g_failures = 0;

#define CHECK(cond, ...) do { \
    ++g_checks; \
    if (!(cond)) { ++g_failures; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* ---------------- 独立朴素参考 ---------------- */

typedef struct { char *p; size_t len; } RefSeg;
typedef struct { RefSeg *s; size_t n; } RefSplit;

static RefSplit ref_split(const char *data, size_t n, unsigned char sep) {
    RefSplit r = { NULL, 0 };
    size_t cap = n + 1;
    r.s = (RefSeg *)malloc(cap * sizeof(RefSeg));
    size_t k = 0, start = 0;
    for (size_t i = 0; i <= n; ++i) {
        if (i == n || (unsigned char)data[i] == sep) {
            size_t len = i - start;
            char *p = (char *)malloc(len + 1);
            memcpy(p, data + start, len);
            p[len] = 0;
            r.s[k].p = p;
            r.s[k].len = len;
            ++k;
            start = i + 1;
        }
    }
    r.n = k;
    return r;
}

static void ref_free(RefSplit *r) {
    for (size_t i = 0; i < r->n; ++i) free(r->s[i].p);
    free(r->s);
    r->s = NULL; r->n = 0;
}

/* 把三条 API 的结果都与参考对拍。 */
static void compare_all(const char *name, const char *data, size_t n,
                        unsigned char sep) {
    RefSplit ref = ref_split(data, n, sep);

    /* 1) sf_scan_ends：精确容量表 */
    uint32_t *ends = (uint32_t *)malloc((ref.n + 1) * sizeof(uint32_t));
    size_t got = sf_scan_ends(data, n, sep, ends, ref.n);
    CHECK(got == ref.n, "%s scan count %zu != ref %zu", name, got, ref.n);
    for (size_t i = 0; i < ref.n && got == ref.n; ++i) {
        size_t st = (i == 0) ? 0 : (size_t)ends[i - 1] + 1;
        size_t en = ends[i];
        CHECK(en >= st, "%s scan seg %zu end<start", name, i);
        size_t len = en - st;
        CHECK(len == ref.s[i].len, "%s scan seg %zu len %zu != %zu",
              name, i, len, ref.s[i].len);
        CHECK(memcmp(data + st, ref.s[i].p, len) == 0,
              "%s scan seg %zu bytes mismatch", name, i);
    }
    /* 容量不足必须报错而不是截断 */
    if (ref.n > 1) {
        uint32_t tiny[1];
        size_t r2 = sf_scan_ends(data, n, sep, tiny, 1);
        CHECK(r2 == (size_t)-1, "%s scan cap overflow should return -1", name);
    }
    free(ends);

    /* 2) sf_cut_blob：头 + ends 表 + 整串副本 */
    void *blob = NULL; size_t blen = 0;
    int rc = sf_cut_blob(data, n, sep, &blob, &blen);
    CHECK(rc == 0 && blob != NULL, "%s cut_blob rc=%d", name, rc);
    if (rc == 0) {
        const sf_blob_hdr *h = sf_blob_header(blob);
        CHECK(h->magic == SF_MAGIC && h->version == SF_VERSION,
              "%s blob magic/version", name);
        CHECK(h->n == (uint32_t)n && h->nseg == (uint32_t)ref.n &&
              h->ends_count == (uint32_t)ref.n && h->data_len == (uint32_t)n,
              "%s blob hdr n/nseg/ends/data", name);
        const uint32_t *be = sf_blob_ends(blob);
        const char *bd = sf_blob_data(blob);
        CHECK(memcmp(bd, data, n) == 0, "%s blob data copy", name);
        CHECK(be[ref.n - 1] == (uint32_t)n, "%s blob last end", name);
        for (size_t i = 0; i < ref.n; ++i) {
            size_t st = (i == 0) ? 0 : (size_t)be[i - 1] + 1;
            size_t en = be[i];
            size_t len = en - st;
            CHECK(len == ref.s[i].len, "%s blob seg %zu len", name, i);
            CHECK(memcmp(bd + st, ref.s[i].p, len) == 0,
                  "%s blob seg %zu bytes", name, i);
        }
        CHECK(blen == sizeof(sf_blob_hdr) + ref.n * sizeof(uint32_t) + n,
              "%s blob len %zu", name, blen);
        sf_blob_free(blob);
    }

    /* 3) sf_index_alloc */
    uint32_t *iends = NULL; size_t in = 0;
    rc = sf_index_alloc(data, n, sep, &iends, &in);
    CHECK(rc == 0 && iends != NULL && in == ref.n, "%s index_alloc", name);
    if (rc == 0) {
        for (size_t i = 0; i < ref.n; ++i) {
            size_t st = (i == 0) ? 0 : (size_t)iends[i - 1] + 1;
            size_t len = iends[i] - st;
            CHECK(len == ref.s[i].len && memcmp(data + st, ref.s[i].p, len) == 0,
                  "%s index seg %zu", name, i);
        }
        sf_table_free(iends);
    }

    /* 4) sf_split_owned：每段独立块，内容一致且带 NUL */
    char **parts = NULL; size_t pn = 0;
    rc = sf_split_owned(data, n, sep, &parts, &pn);
    CHECK(rc == 0 && parts != NULL && pn == ref.n, "%s owned rc/pn", name);
    if (rc == 0) {
        for (size_t i = 0; i < pn; ++i) {
            /* 长度口径：拷贝 len 字节且第 len 字节是终止 NUL；
             * 段内允许内嵌 NUL（二进制安全），不用 strlen 判定。 */
            CHECK(memcmp(parts[i], ref.s[i].p, ref.s[i].len) == 0 &&
                  parts[i][ref.s[i].len] == '\0', "%s owned seg %zu bytes/NUL", name, i);
        }
        /* 单独释放中间一段，其余段必须完好（题面第 6 条） */
        if (pn >= 3) {
            char *victim = parts[1];
            sf_seg_free(victim);
            parts[1] = NULL;
            for (size_t i = 0; i < pn; ++i) {
                if (i == 1) continue;
                CHECK(memcmp(parts[i], ref.s[i].p, ref.s[i].len) == 0,
                      "%s after solo-free seg %zu corrupted", name, i);
            }
            /* 剩余段逐个单独释放，最后释放数组 */
            for (size_t i = 0; i < pn; ++i)
                if (parts[i]) sf_seg_free(parts[i]);
            free(parts);
        } else {
            sf_segments_free(parts, pn);
        }
    }

    ref_free(&ref);
}

/* ---------------- 固定向量（含空段的经典用例） ---------------- */

static void test_fixed(void) {
    struct { const char *s; char sep; const char *expect; } cases[] = {
        { "",            ',', "\1" },                 /* 一个空段 */
        { ",",            ',', "\2\0\0" },           /* 一个逗号 -> 两个空段 */
        { ",,",          ',', "\3\0\0\0" },          /* 两个逗号 -> 三个空段 */
        { "a,",          ',', "\2a\0" },
        { ",a",          ',', "\2\0a" },
        { "a,,b",        ',', "\3a\0\0b" },
        { "a,b,c,d",     ',', "\4a\0b\0c\0d" },
        { "x;y;",        ';', "\3x\0y\0" },
        { "||",          '|', "\3\0\0\0" },
        { "one|two|",    '|', "\3one\0two\0" },
        { "no-sep-here", ',', "\1no-sep-here" },
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        const char *s = cases[c].s;
        size_t n = strlen(s);
        char sep = cases[c].sep;
        RefSplit ref = ref_split(s, n, (unsigned char)sep);
        /* expect 首字节是段数，其后是各段 NUL 拼接 */
        unsigned expect_n = (unsigned char)cases[c].expect[0];
        CHECK(ref.n == expect_n, "fixed[%zu] ref n=%zu expect %u (%s)",
              c, ref.n, expect_n, s);
        const char *p = cases[c].expect + 1;
        for (size_t i = 0; i < expect_n; ++i) {
            size_t l = strlen(p);
            CHECK(i < ref.n && ref.s[i].len == l && memcmp(ref.s[i].p, p, l) == 0,
                  "fixed[%zu] seg %zu expect [%s]", c, i, p);
            p += l + 1;
        }
        compare_all("fixed", s, n, (unsigned char)sep);
        ref_free(&ref);
    }
}

/* ---------------- 小字母表全枚举 ---------------- */

static void test_exhaustive(void) {
    /* 长度 0..6，字母表 {a, ,}（空格不是分隔符，逗号才是），分隔符 ',' */
    const char alpha[] = {'a', ',', ' '};
    for (int len = 0; len <= 6; ++len) {
        size_t total = 1;
        for (int i = 0; i < len; ++i) total *= 3;
        for (size_t code = 0; code < total; ++code) {
            char buf[8];
            size_t x = code;
            for (int i = 0; i < len; ++i) { buf[i] = alpha[x % 3]; x /= 3; }
            compare_all("enum-comma", buf, (size_t)len, ',');
        }
    }
    /* 换分隔符 ; 再枚举长度 0..5 */
    const char alpha2[] = {'x', ';', 'z'};
    for (int len = 0; len <= 5; ++len) {
        size_t total = 1;
        for (int i = 0; i < len; ++i) total *= 3;
        for (size_t code = 0; code < total; ++code) {
            char buf[8];
            size_t x = code;
            for (int i = 0; i < len; ++i) { buf[i] = alpha2[x % 3]; x /= 3; }
            compare_all("enum-semi", buf, (size_t)len, ';');
        }
    }
}

/* ---------------- 确定性随机对拍（含任意字节与分隔符 0xFF/0x00） ---------------- */

static uint64_t rng_state = 0x123456789abcdef0ULL;
static unsigned rnd(void) {
    uint64_t x = rng_state;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    rng_state = x;
    return (unsigned)(x >> 32);
}

static void test_random(void) {
    for (int t = 0; t < 4000; ++t) {
        unsigned char sep = (unsigned char)(rnd() & 0xff);
        size_t n = rnd() % 64;
        unsigned char buf[128];
        unsigned mode = rnd() % 4;
        for (size_t i = 0; i < n; ++i) {
            if (mode == 0) buf[i] = (unsigned char)(rnd() & 0xff);          /* 任意二进制 */
            else if (mode == 1) buf[i] = (rnd() % 3 == 0) ? sep : (unsigned char)('a' + rnd() % 5);
            else if (mode == 2) buf[i] = (rnd() % 2 == 0) ? sep : (unsigned char)('x');
            else buf[i] = (unsigned char)(rnd() % 4 == 0 ? 0 : 'q');       /* 含 NUL */
        }
        compare_all("random", (const char *)buf, n, sep);
    }
    /* 显式嵌入 NUL 的用例（长度口径，不能当 C 串） */
    {
        const char bin[] = {'a', 0, ',', 'b', 0, ',', ',', 0xFF};
        compare_all("binary-nul", bin, sizeof bin, ',');
        compare_all("binary-nul-sep0", bin, sizeof bin, 0);
    }
}

/* ---------------- 二十万段规模 ---------------- */

static void test_large(void) {
    const size_t N = 200000;
    size_t cap = N * 21 + 64;
    char *s = (char *)malloc(cap);
    CHECK(s != NULL, "large alloc");
    size_t p = 0;
    for (size_t i = 0; i < N; ++i) {
        int w = snprintf(s + p, cap - p, "seg%017zu", i); /* 恰好 20 字节 */
        CHECK(w == 20, "segment token width");
        p += (size_t)w;
        if (i + 1 < N) s[p++] = ',';
    }
    s[p] = 0;
    size_t L = p;
    CHECK(L == 21 * N - 1, "large fixture L=%zu", L);

    CHECK(sf_count_segments(s, L, ',') == N, "large count");
    uint32_t *ends = (uint32_t *)malloc(N * sizeof(uint32_t));
    size_t got = sf_scan_ends(s, L, ',', ends, N);
    CHECK(got == N, "large scan got %zu", got);
    CHECK(ends[0] == 20, "large first end %u", ends[0]);
    CHECK(ends[N - 1] == (uint32_t)L, "large last end");
    CHECK(ends[1] == 41, "large second end %u", ends[1]); /* 20 + 1 逗号 + 20 */
    free(ends);

    void *blob = NULL; size_t blen = 0;
    CHECK(sf_cut_blob(s, L, ',', &blob, &blen) == 0, "large blob");
    const sf_blob_hdr *h = sf_blob_header(blob);
    CHECK(h->nseg == N && h->ends_count == N && h->data_len == (uint32_t)L,
          "large blob hdr");
    const uint32_t *be = sf_blob_ends(blob);
    const char *bd = sf_blob_data(blob);
    CHECK(be[0] == 20, "large blob first end %u", be[0]);
    CHECK(be[N - 1] == (uint32_t)L, "large blob last end");
    CHECK(blen == sizeof(sf_blob_hdr) + N * sizeof(uint32_t) + L,
          "large blob total len");
    CHECK(memcmp(bd, "seg00000000000000000", 20) == 0, "large first seg");
    char expect_last[32];
    snprintf(expect_last, sizeof expect_last, "seg%017zu", N - 1);
    size_t last_st = (size_t)be[N - 2] + 1;
    CHECK((size_t)be[N - 1] - last_st == 20 &&
          memcmp(bd + last_st, expect_last, 20) == 0, "large last seg");
    sf_blob_free(blob);

    char **parts = NULL; size_t pn = 0;
    CHECK(sf_split_owned(s, L, ',', &parts, &pn) == 0 && pn == N, "large owned");
    char expect_mid[32];
    snprintf(expect_mid, sizeof expect_mid, "seg%017zu", 123456UL);
    CHECK(memcmp(parts[123456], expect_mid, 20) == 0, "large owned mid");
    sf_segments_free(parts, pn);
    free(s);
}

int main(void) {
    setbuf(stdout, NULL);
    test_fixed();
    test_exhaustive();
    test_random();
    test_large();

    /* 账本的正确用法单独测（上面的复合字面量调用仅为占位，这里正式测） */
    sf_stats_reset();
    uint64_t c = 0, ib = 0, rb = 0;
    void *b = NULL; size_t bl = 0;
    CHECK(sf_cut_blob("a,b", 3, ',', &b, &bl) == 0, "stats blob call");
    sf_blob_free(b);
    uint32_t *te = NULL; size_t tn = 0;
    CHECK(sf_index_alloc("x", 1, ',', &te, &tn) == 0, "stats index call");
    sf_table_free(te);
    sf_stats_get(&c, &ib, &rb);
    CHECK(c == 2, "stats calls=%llu", (unsigned long long)c);
    CHECK(ib == 4, "stats in_bytes=%llu", (unsigned long long)ib); /* 3 + 1 */
    CHECK(rb > 0, "stats result_bytes");

    /* 非法参数 */
    CHECK(sf_cut_blob(NULL, 3, ',', &b, &bl) == -1, "null s");
    CHECK(sf_scan_ends("a", 1, ',', NULL, 4) == (size_t)-1, "null ends");
    CHECK(sf_split_owned("a", 1, ',', NULL, NULL) == -1, "null out");

    printf("test_splitfast: %ld checks, %ld failures -> %s\n",
           g_checks, g_failures, g_failures ? "FAIL" : "PASS");
    return g_failures ? 1 : 0;
}
