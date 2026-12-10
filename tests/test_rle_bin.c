/* 二进制 PackBits 风格 RLE 的 C 侧单元测试。 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "perf3.h"

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s (line %d)\n", msg, __LINE__); failures++; } \
} while (0)

static void roundtrip(const unsigned char *in, size_t n, const char *name) {
    size_t cap = p3_rle_bin_maxlen(n) + 1;
    unsigned char *enc = malloc(cap);
    unsigned char *dec = malloc(n ? n : 1);
    size_t en = p3_rle_encode_bin(in, n, enc, cap);
    CHECK(en != (size_t)-1, "encode should not fail");
    CHECK(en <= p3_rle_bin_maxlen(n), "encoded within maxlen bound");
    size_t dl = p3_rle_bin_decoded_len(enc, en);
    CHECK(dl == n, "decoded_len matches input length");
    size_t dn = p3_rle_decode_bin(enc, en, dec, n ? n : 1);
    CHECK(dn == n, "decode length matches input length");
    CHECK(n == 0 || memcmp(dec, in, n) == 0, name);
    free(enc);
    free(dec);
}

int main(void) {
    setbuf(stdout, NULL);

    /* 基本混合：重复 + 字面量 */
    roundtrip((const unsigned char *)"aaabbbcccd", 10, "basic mix");
    roundtrip((const unsigned char *)"", 0, "empty");
    roundtrip((const unsigned char *)"x", 1, "single byte");
    roundtrip((const unsigned char *)"xy", 2, "two distinct");
    roundtrip((const unsigned char *)"xx", 2, "two equal");

    /* 全不同字节：输出必须比原长 */
    unsigned char distinct[300];
    for (size_t i = 0; i < sizeof distinct; i++) distinct[i] = (unsigned char)i;
    size_t cap = p3_rle_bin_maxlen(sizeof distinct);
    unsigned char enc[512];
    size_t en = p3_rle_encode_bin(distinct, sizeof distinct, enc, sizeof enc);
    CHECK(en > sizeof distinct, "incompressible expands");
    CHECK(en <= cap, "expansion stays within maxlen bound");
    roundtrip(distinct, sizeof distinct, "all distinct 300");

    /* 上界对所有规模都必须充分；n>=2 起严格 < 1.5n */
    for (size_t n = 1; n <= 5000; n++) {
        CHECK(p3_rle_bin_maxlen(n) >= n + 1, "bound covers at least one header");
        if (n >= 2) CHECK(p3_rle_bin_maxlen(n) <= n + n / 2, "bound <= 1.5n for n>=2");
    }
    CHECK(p3_rle_bin_maxlen(0) == 0, "maxlen(0) == 0");

    /* 块边界：128 / 129 / 255 / 256 / 4096 个相同字节 */
    for (size_t n = 127; n <= 4096; n++) {
        unsigned char *big = malloc(n);
        memset(big, 'Q', n);
        roundtrip(big, n, "long run");
        free(big);
    }
    {
        size_t n = 129;
        unsigned char *big = malloc(n);
        memset(big, 'Q', n);
        size_t e2 = p3_rle_encode_bin(big, n, enc, sizeof enc);
        /* 128 重复块 + 1 重复块：两个头两个数据，共 4 字节 */
        CHECK(e2 == 4, "129 same -> 4 bytes");
        free(big);
    }

    /* 含 NUL 与全字节域（二进制安全） */
    unsigned char bins[256];
    for (int i = 0; i < 256; i++) bins[i] = (unsigned char)i;
    roundtrip(bins, 256, "full byte domain");
    unsigned char zeros[1000];
    memset(zeros, 0, sizeof zeros);
    roundtrip(zeros, sizeof zeros, "all NUL");

    /* 缓冲不足必须报错而不是越界 */
    unsigned char small[2];
    CHECK(p3_rle_encode_bin(distinct, 100, small, sizeof small) == (size_t)-1,
          "encode reports insufficient capacity");
    CHECK(p3_rle_decode_bin(enc, en, small, sizeof small) == (size_t)-1,
          "decode reports insufficient capacity");

    /* 损坏输入：保留头 128、截断的块 */
    unsigned char bad1[] = {128, 'a'};
    CHECK(p3_rle_decode_bin(bad1, sizeof bad1, small, sizeof small) == (size_t)-1,
          "reserved header rejected");
    unsigned char bad2[] = {5, 'a', 'b'};  /* 声称 6 个字面量，只给 2 个 */
    CHECK(p3_rle_decode_bin(bad2, sizeof bad2, small, sizeof small) == (size_t)-1,
          "truncated literal rejected");
    unsigned char bad3[] = {255};  /* 重复块缺数据字节 */
    CHECK(p3_rle_decode_bin(bad3, sizeof bad3, small, sizeof small) == (size_t)-1,
          "truncated run rejected");

    /* 批量接口：一次调用处理多条，记录每条压后长度 */
    const char *raw[4] = {"aaaa", "abcdef", "zzzzzzzzzzzzzz", "xyxyxy"};
    const unsigned char *items[4];
    size_t lens[4];
    for (int i = 0; i < 4; i++) {
        items[i] = (const unsigned char *)raw[i];
        lens[i] = strlen(raw[i]);
    }
    size_t total_in = 0;
    for (int i = 0; i < 4; i++) total_in += lens[i];
    unsigned char *bout = malloc(p3_rle_bin_maxlen(total_in) + 4);
    unsigned char *back = malloc(total_in);
    size_t out_lens[4] = {0};
    size_t bn = p3_rle_encode_bin_batch(items, lens, 4, bout,
                                        p3_rle_bin_maxlen(total_in) + 4, out_lens);
    CHECK(bn != (size_t)-1, "batch encode ok");
    size_t sum = 0;
    for (int i = 0; i < 4; i++) sum += out_lens[i];
    CHECK(sum == bn, "per-item lens sum to batch total");

    /* 用记录的长度切分批量输出，逐条解码回原批 */
    const unsigned char *views[4];
    size_t off = 0;
    for (int i = 0; i < 4; i++) { views[i] = bout + off; off += out_lens[i]; }
    size_t dec_lens[4] = {0};
    size_t dn = p3_rle_decode_bin_batch(views, out_lens, 4, back, total_in, dec_lens);
    CHECK(dn == total_in, "batch decode length");
    off = 0;
    for (int i = 0; i < 4; i++) {
        CHECK(dec_lens[i] == lens[i], "batch item decoded length");
        CHECK(memcmp(back + off, raw[i], lens[i]) == 0, "batch item roundtrip");
        off += lens[i];
    }

    /* 空批次 */
    CHECK(p3_rle_encode_bin_batch(NULL, NULL, 0, bout, 1, NULL) == 0, "empty batch");

    /* 随机模糊：随机长度 + 随机游程/随机字节，覆盖全字节域 */
    srand(12345);
    for (int trial = 0; trial < 2000; trial++) {
        size_t n = (size_t)(rand() % 3000);
        unsigned char *fuzz = malloc(n ? n : 1);
        size_t p = 0;
        while (p < n) {
            unsigned char v = (unsigned char)rand();
            size_t run = 1 + (size_t)(rand() % 200);
            if (run > n - p) run = n - p;
            memset(fuzz + p, v, run);
            p += run;
        }
        roundtrip(fuzz, n, "fuzz");
        /* 输出必须满足 1.5x 上界（n>=2） */
        size_t fc = p3_rle_bin_maxlen(n);
        unsigned char *fe = malloc(fc);
        size_t fe_n = p3_rle_encode_bin(fuzz, n, fe, fc);
        CHECK(fe_n != (size_t)-1 && fe_n <= fc, "fuzz within bound");
        free(fe);
        free(fuzz);
    }

    free(bout);
    free(back);

    if (failures == 0) {
        printf("test_rle_bin: all checks passed\n");
        return 0;
    }
    printf("test_rle_bin: %d check(s) failed\n", failures);
    return 1;
}
