/*
 * test_tokx.c —— tokx 多分隔符切分的功能与一致性测试。
 *
 * 覆盖：
 *   - 题面语义：连续分隔符不产生空词、首尾分隔符丢弃、空分隔符集合整串
 *     一个词（含空串约定）、空串+非空集合得 0 词；
 *   - 高字节 / 段内 NUL（显式长度构造，不用会被 \x 转义吞字的字面量）；
 *   - tkx_index / tkx_pack / tkx_cut_blob 三条 API 与独立参考扫描一致；
 *   - 强制分发 scalar / avx2 / avx512 三条内核，逐字节对拍数千组随机串；
 *   - blob 自描述头、偏移表自洽、重复切分释放无泄漏（配合 ASan）。
 *
 * 退出码：0 全部通过，非 0 有失败。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "tokx.h"

static int g_checks = 0;
static int g_failures = 0;

#define CHECK(cond, msg) do { \
    g_checks++; \
    if (!(cond)) { g_failures++; printf("  FAIL [%s impl=%s]: %s\n", tag, impl_name, (msg)); } \
} while (0)

static const char *impl_name = "?";
static int impl_cur = 0;
static const char *tag = "case";

/* ---------------- 独立参考：题面逐字符判定 ---------------- */
typedef struct {
    uint32_t start;
    uint32_t len;
} ref_span;

/* 与 Python 参考同构的朴素状态机；nd==0 时整串（含 n==0）算一个词。 */
static size_t ref_tokenize(const unsigned char *s, size_t n,
                          const unsigned char *d, size_t nd,
                          ref_span *out, size_t cap) {
    if (nd == 0) {
        if (cap >= 1) { out[0].start = 0; out[0].len = (uint32_t)n; }
        return 1;
    }
    size_t w = 0, st = 0;
    int in = 0;
    for (size_t i = 0; i < n; ++i) {
        int isd = 0;
        for (size_t k = 0; k < nd; ++k) if (s[i] == d[k]) { isd = 1; break; }
        if (isd) {
            if (in) {
                if (w < cap) { out[w].start = (uint32_t)st; out[w].len = (uint32_t)(i - st); }
                w++;
                in = 0;
            }
        } else if (!in) {
            st = i;
            in = 1;
        }
    }
    if (in) {
        if (w < cap) { out[w].start = (uint32_t)st; out[w].len = (uint32_t)(n - st); }
        w++;
    }
    return w;
}

static int dset_contains(const char *d, size_t nd, unsigned char c) {
    for (size_t i = 0; i < nd; ++i) if ((unsigned char)d[i] == c) return 1;
    return 0;
}

/* 用一套输入在指定实现下跑全部 API 并与参考比对。 */
static void check_one(const unsigned char *s, size_t n,
                     const char *dstr, size_t nd, const char *label) {
    tag = label;
    unsigned char dmask[256];
    tkx_build_mask(dmask, dstr, nd);

    size_t dc = 0; /* 输入中属于分隔符集合的字节总数 */
    for (size_t i = 0; i < n; ++i)
        if (dset_contains(dstr, nd, s[i])) dc++;

    ref_span ref[2048];
    size_t rw = ref_tokenize(s, n, (const unsigned char *)dstr, nd, ref, 2048);
    CHECK(rw <= 2048, "参考词数超上限");

    /* ---- tkx_index：词首起点 ---- */
    uint32_t *st = (uint32_t *)malloc((n + 2) * sizeof(uint32_t));
    CHECK(st != NULL, "index 缓冲分配");
    size_t iw = tkx_index((const char *)s, n, dstr, nd, st, n + 2);
    CHECK(iw == rw, "index 词数与参考一致");
    if (iw == rw) {
        for (size_t i = 0; i < rw; ++i)
            CHECK(st[i] == ref[i].start, "index 词首起点与参考一致");
    }
    free(st);

    /* ---- tkx_pack：累积偏移 + 压实载荷 ---- */
    uint32_t *off = (uint32_t *)malloc((n + 2) * sizeof(uint32_t));
    unsigned char *pay = (unsigned char *)malloc(n + 128);
    CHECK(off && pay, "pack 缓冲分配");
    size_t pw = tkx_pack((const char *)s, n, dstr, nd, off, n + 2, pay);
    CHECK(pw == rw, "pack 词数与参考一致");
    if (pw == rw && rw <= 2048) {
        CHECK(off[0] == 0, "pack off[0]==0");
        uint32_t cum = 0;
        for (size_t i = 0; i < rw; ++i) {
            CHECK(off[i] == cum, "pack off[i] 为累积长度");
            CHECK(off[i + 1] - off[i] == ref[i].len, "pack 段长与参考一致");
            CHECK(memcmp(pay + off[i], s + ref[i].start, ref[i].len) == 0,
                  "pack 段内容与原串对应区间一致");
            cum += ref[i].len;
        }
        CHECK(off[rw] == cum, "pack 末偏移==载荷总长");
    }

    /* ---- tkx_cut_blob：自描述整块 ---- */
    void *blob = NULL;
    size_t blen = 0;
    int rc = tkx_cut_blob((const char *)s, n, dstr, nd, &blob, &blen);
    CHECK(rc == 0 && blob != NULL, "cut_blob 成功");
    if (rc == 0 && blob) {
        const tkx_blob_hdr *h = tkx_blob_header(blob);
        CHECK(h->magic == TOKX_MAGIC, "blob magic");
        CHECK(h->version == TOKX_VERSION, "blob version");
        CHECK(h->n == (uint32_t)n, "blob n");
        CHECK(h->w == (uint32_t)rw, "blob w");
        CHECK(h->payload_len == (uint32_t)(n - dc), "blob payload_len = n - 分隔符字节数");
        size_t expect_len = sizeof(tkx_blob_hdr) + (rw + 1) * 4 + h->payload_len + 1;
        CHECK(blen == expect_len, "blob 逻辑长度");
        const uint32_t *bo = tkx_blob_offsets(blob);
        const char *bp = tkx_blob_payload(blob);
        for (size_t i = 0; i < rw; ++i) {
            size_t len = (size_t)(bo[i + 1] - bo[i]);
            CHECK(len == ref[i].len, "blob 段长一致");
            CHECK(memcmp(bp + bo[i], s + ref[i].start, len) == 0, "blob 段内容一致");
        }
        tkx_blob_free(blob);
    }

    free(off);
    free(pay);
}

/* 手工期望向量（可打印 ASCII 用字符串；二进制用显式数组）。 */
static void fixed_cases(void) {
    struct {
        const char *s;       /* NUL 结尾（仅用于纯 ASCII 用例） */
        const char *d;
        size_t nd;
        size_t nw;
    } cases[] = {
        {"",              "",   0, 1},   /* 空集合：空串 -> 一个空词（约定） */
        {"abc",           "",   0, 1},   /* 空集合：整串一个词 */
        {"",              ",",  1, 0},
        {",",             ",",  1, 0},
        {",,",            ",",  1, 0},
        {"a",             ",",  1, 1},
        {"a,",            ",",  1, 1},
        {",a",            ",",  1, 1},
        {"a,b",           ",",  1, 2},
        {"a,,b",          ",",  1, 2},
        {",a,b,",         ",",  1, 2},
        {"abc,,d,",      ",",  1, 2},
        {"a;b;c",         ";",  1, 3},
        {"a,b;c|d",       ",;|",3, 4},
        {"  a  b ",       " ",  1, 2},
        {"a\t\tb",        "\t", 1, 2},
        {"a\nb\n",        "\n", 1, 2},
        {"x,y;z",         ",;", 2, 3},
    };
    for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); ++c) {
        size_t n = strlen(cases[c].s);
        /* 先只验词数（check_one 会做完整对拍；这里额外断言题面计数）。 */
        size_t w = tkx_count_words(cases[c].s, n, cases[c].d, cases[c].nd, NULL);
        char lbl[64];
        snprintf(lbl, sizeof lbl, "fixed#%zu", c);
        tag = lbl;
        CHECK(w == cases[c].nw, "固定用例词数符合题面");
        check_one((const unsigned char *)cases[c].s, n, cases[c].d, cases[c].nd, lbl);
    }

    /* 高字节 + 显式长度。 */
    {
        unsigned char s[] = {0xff, 0xfe, ',', 0xff};
        check_one(s, sizeof s, ",", 1, "high-bytes");
        size_t w = tkx_index((const char *)s, sizeof s, ",", 1,
                             (uint32_t[]){0,0,0}, 3);
        CHECK(w == 2, "高字节用例词数=2");
    }
    /* 段内 NUL：a NUL b , , c NUL（n=7）。 */
    {
        unsigned char s[7] = {'a', 0, 'b', ',', ',', 'c', 0};
        void *blob = NULL; size_t blen = 0;
        int rc = tkx_cut_blob((const char *)s, 7, ",", 1, &blob, &blen);
        CHECK(rc == 0 && blob, "NUL 用例 blob");
        if (blob) {
            const tkx_blob_hdr *h = tkx_blob_header(blob);
            const uint32_t *o = tkx_blob_offsets(blob);
            const char *p = tkx_blob_payload(blob);
            CHECK(h->w == 2, "NUL 用例词数=2（连续逗号合并）");
            static const unsigned char want0[3] = {'a', 0, 'b'}; /* 不能写 "a\x00b"：\x 会吞掉 b */
            CHECK(o[1] - o[0] == 3 && memcmp(p + o[0], want0, 3) == 0,
                  "首段 a\\0b 完整保留");
            CHECK(o[2] - o[1] == 2 && memcmp(p + o[1], "c\x00", 2) == 0,
                  "尾段 c\\0 完整保留");
            tkx_blob_free(blob);
        }
    }
}

static unsigned g_rng = 0x12345678u;
static unsigned xr(void) {
    unsigned x = g_rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    g_rng = x;
    return x;
}

static void fuzz_one_impl(int impl) {
    static const unsigned char pool[] = {',', ';', '|', ' ', '\t', '\n', '\r',
                                       ':', 0x7f, 0xff, 'a', 'b', '0', '9'};
    for (int t = 0; t < 3000; ++t) {
        size_t nd = xr() % 11; /* 0..10，覆盖空集与标量回退阈值附近 */
        unsigned char d[16];
        for (size_t k = 0; k < nd; ++k) d[k] = pool[xr() % sizeof(pool)];
        /* 去重（集合语义）：简单冒泡去重 */
        size_t dnd = 0;
        for (size_t k = 0; k < nd; ++k) {
            int dup = 0;
            for (size_t j = 0; j < dnd; ++j) if (d[j] == d[k]) { dup = 1; break; }
            if (!dup) d[dnd++] = d[k];
        }
        nd = dnd;

        size_t n = xr() % 600;
        unsigned char *s = (unsigned char *)malloc(n ? n : 1);
        for (size_t i = 0; i < n; ++i) {
            unsigned r = xr() % 10;
            if (nd > 0 && r < 4) s[i] = d[xr() % nd];      /* 分隔符密集 */
            else if (r < 6) s[i] = (unsigned char)('a' + xr() % 26);
            else s[i] = pool[xr() % sizeof(pool)];         /* 可能含分隔符池字节 */
        }
        char lbl[64];
        snprintf(lbl, sizeof lbl, "fuzz#%d-%d", impl, t);
        check_one(s, n, (const char *)d, nd, lbl);
        free(s);
    }
}

static void stability(void) {
    /* 200 轮大负载 blob 分配/释放，配合 ASan 查泄漏与越界。 */
    size_t N = 4000;
    size_t cap = N * 22 + 16;
    char *s = (char *)malloc(cap);
    size_t p = 0;
    for (size_t i = 0; i < N; ++i) {
        int w = snprintf(s + p, cap - p, "seg%017zu", i); /* 恰好 20 字节 */
        p += (size_t)w;
        if (i + 1 < N) s[p++] = ',';
    }
    for (int r = 0; r < 200; ++r) {
        void *b = NULL; size_t bl = 0;
        int rc = tkx_cut_blob(s, p, ",", 1, &b, &bl);
        CHECK(rc == 0 && b, "稳定性轮 blob");
        if (b) {
            const tkx_blob_hdr *h = tkx_blob_header(b);
            CHECK(h->w == (uint32_t)N, "稳定性词数");
            tkx_blob_free(b);
        }
        uint32_t *off = malloc((N + 2) * 4);
        unsigned char *pay = malloc(p + 128);
        size_t w = tkx_pack(s, p, ",", 1, off, N + 2, pay);
        CHECK(w == N, "稳定性 pack 词数");
        free(off); free(pay);
    }
    free(s);
}

int main(void) {
    setbuf(stdout, NULL);
    printf("tkx 测试（编译期 x86=%d，运行时分发=%s）\n",
#if defined(__x86_64__) || defined(_M_X64)
           1,
#else
           0,
#endif
           tkx_impl());

    int impls[3] = {3, 2, 1};
    const char *names[3] = {"scalar", "avx2", "avx512"};
#if defined(__x86_64__) || defined(_M_X64)
    int have_avx2 = __builtin_cpu_supports("avx2");
    int have_avx512 = __builtin_cpu_supports("avx512vbmi2");
#else
    int have_avx2 = 0, have_avx512 = 0;
#endif
    for (int q = 0; q < 3; ++q) {
        int im = impls[q];
        if (im == 2 && !have_avx2) continue;
        if (im == 1 && !have_avx512) continue;
        impl_cur = im; impl_name = names[q];
        tkx_test_force_impl(im);
        printf("\n==== 强制内核 %s ====\n", impl_name);
        fixed_cases();
        fuzz_one_impl(im);
        if (im == 3) stability(); /* 稳定性只跑一次（与内核无关的分配路径） */
    }

    printf("\n== test_tokx: %d checks, %d failures ==\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
