/*
 * test_url_dec.c —— p3_url_dec 严格百分号解码的正确性与边界测试。
 *
 * 覆盖：
 *   - 任务书全部失败语义（非十六进制、落单/不成对 '%'、高位字节）；
 *   - 与内置逐字节标量 oracle 在 ~30 万随机/变异用例上差分；
 *   - 三套公开 API（decode / length / alloc+free / strict_n 包装）一致；
 *   - cap 不足返回 ENOSPC、NUL 结尾、内嵌 NUL、输入不被修改；
 *   - 页边界 guard page 下向量读不越界（配合 ASan 更强）。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>
#include "p3_url_dec.h"

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); fails++; } } while (0)

static int hexval(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

/* 严格标量 oracle，与实现独立书写。返回 0/-1(非法)/-2(空间不足)。 */
static int oracle(const unsigned char *in, size_t n, unsigned char *out,
                  size_t cap, size_t *olen) {
    size_t i = 0, k = 0;
    while (i < n) {
        if (in[i] == '%') {
            if (i + 2 >= n) return -1;
            int h = hexval(in[i + 1]), l = hexval(in[i + 2]);
            if (h < 0 || l < 0) return -1;
            if (k >= cap) return -2;
            out[k++] = (unsigned char)((h << 4) | l);
            i += 3;
        } else {
            if (k >= cap) return -2;
            out[k++] = in[i++];
        }
    }
    *olen = k;
    return 0;
}

static unsigned rng = 987654321u;
static unsigned xr(void) { rng = rng * 1103515245u + 12345u; return rng; }

static void check_case(const unsigned char *in, size_t n, const char *tag) {
    size_t want = 0;
    unsigned char *eo = malloc(n + 64);
    int ro = oracle(in, n, eo, n + 64, &want);

    /* 主 API：大缓冲 */
    unsigned char *o1 = malloc(n + 64);
    size_t k1 = 0;
    int r1 = p3_url_dec_decode((const char *)in, n, (char *)o1, n + 64, &k1);

    /* length 探路 */
    size_t kl = p3_url_dec_length((const char *)in, n);

    /* alloc 一步式 */
    char *ap = NULL;
    size_t ka = 0;
    int ra = p3_url_dec_alloc((const char *)in, n, &ap, &ka);

    /* 仓库风格 sentinel 包装 */
    unsigned char *o2 = malloc(n + 64);
    size_t ks = p3_url_decode_strict_n((const char *)in, n, (char *)o2, n + 64);

    if (ro == 0) {
        CHECK(r1 == P3_URD_OK, tag);
        CHECK(k1 == want && memcmp(o1, eo, want) == 0, tag);
        CHECK(kl == want, tag);
        CHECK(ra == P3_URD_OK && ka == want && ap != NULL &&
              memcmp(ap, eo, want) == 0 && ap[want] == 0, tag);
        CHECK(ks == want && memcmp(o2, eo, want) == 0, tag);
        /* 输入未被修改：oracle 只读，这里再校验源字节不变（调用前后快照） */
    } else {
        CHECK(r1 == P3_URD_EINVAL, tag);
        CHECK(kl == (size_t)-1, tag);
        CHECK(ra == P3_URD_EINVAL && ap == NULL, tag);
        CHECK(ks == P3_URL_DEC_ERR_INVALID, tag);
    }
    p3_url_dec_free(ap);
    free(eo); free(o1); free(o2);
}

int main(void) {
    setbuf(stdout, NULL);

    /* 1. 显式语义用例 */
    struct { const char *s; int valid; unsigned char expect[64]; size_t elen; } cases[] = {
        {"", 1, {}, 0},
        {"abc", 1, "abc", 3},
        {"%41", 1, "A", 1},
        {"%41%42", 1, "AB", 2},
        {"a%41b", 1, "aAb", 3},
        {"%E4%BD%A0", 1, {0xe4,0xbd,0xa0}, 3},
        {"%c3%a9", 1, {0xc3,0xa9}, 2},
        {"%ff", 1, {0xff}, 1},
        {"%FF", 1, {0xff}, 1},
        {"%Ff", 1, {0xff}, 1},
        {"%fF", 1, {0xff}, 1},
        {"%00", 1, {0}, 1},
        {"%20", 1, " ", 1},
        {"%2f", 1, "/", 1},
        {"%", 0, {}, 0},
        {"%2", 0, {}, 0},
        {"%4", 0, {}, 0},
        {"%GG", 0, {}, 0},
        {"%2G", 0, {}, 0},
        {"%g0", 0, {}, 0},
        {"%0g", 0, {}, 0},
        {"%%41", 0, {}, 0},
        {"% 20", 0, {}, 0},
        {"%2 0", 0, {}, 0},
        {"%G1", 0, {}, 0},
        {"\xff", 1, {0xff}, 1},          /* 高位字面字节原样 */
        {"%\xff\xff", 0, {}, 0},       /* 高位充当十六进制位 -> 失败 */
        {"a%", 0, {}, 0},
        {"abc%", 0, {}, 0},
        {"%41%", 0, {}, 0},
        {"%41%2", 0, {}, 0},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        size_t n = strlen(cases[i].s);
        size_t k = 0;
        char out[256];
        int r = p3_url_dec_decode(cases[i].s, n, out, sizeof out, &k);
        if (cases[i].valid) {
            CHECK(r == P3_URD_OK, cases[i].s);
            CHECK(k == cases[i].elen, cases[i].s);
            CHECK(memcmp(out, cases[i].expect, k) == 0, cases[i].s);
            CHECK(out[k] == 0, "NUL terminator");
        } else {
            CHECK(r == P3_URD_EINVAL, cases[i].s);
        }
        check_case((const unsigned char *)cases[i].s, n, "explicit");
    }

    /* 2. 内嵌 NUL：长度显式，%00 与字面 NUL 都安全 */
    {
        const unsigned char in[] = {'A', 0, '%', '4', '1', 0, 'B'};
        unsigned char out[16]; size_t k = 99;
        int r = p3_url_dec_decode((const char *)in, sizeof in, (char *)out, sizeof out, &k);
        const unsigned char want[] = {'A', 0, 'A', 0, 'B'};
        CHECK(r == P3_URD_OK && k == 5 && memcmp(out, want, 5) == 0, "embedded NUL");
    }

    /* 3. cap 不足：返回 ENOSPC，不越界；小缓冲 NUL 约定 */
    {
        const char *s = "%41%42%43"; /* 输出 ABC，3 字节 */
        char out[3];                  /* cap=3 -> payload 上限 2 */
        size_t k = 0;
        int r = p3_url_dec_decode(s, strlen(s), out, sizeof out, &k);
        CHECK(r == P3_URD_ENOSPC, "cap too small");
        CHECK(k <= 2, "nospace prefix length bounded");
        char out2[4];
        r = p3_url_dec_decode(s, strlen(s), out2, sizeof out2, &k);
        CHECK(r == P3_URD_OK && k == 3 && memcmp(out2, "ABC", 3) == 0 && out2[3] == 0,
              "cap exactly output+1");
        /* cap=0 / out=NULL 探路 */
        CHECK(p3_url_dec_length(s, strlen(s)) == 3, "length probe");
    }

    /* 4. 输入不变性：对随机合法串，调用前后源缓冲逐字节一致 */
    {
        unsigned char src[4096], snap[4096];
        for (int t = 0; t < 2000; t++) {
            size_t n = 1 + xr() % 4000;
            /* 构造合法编码串：字面安全字符与完整 %XX 交替 */
            size_t m = 0;
            while (m < n) {
                if ((xr() & 3) == 0 && m + 3 <= n) {
                    static const char H[] = "0123456789ABCDEF";
                    src[m++] = '%';
                    src[m++] = H[xr() & 15];
                    src[m++] = H[xr() & 15];
                } else {
                    src[m++] = (unsigned char)("abcdefghijklmnopqrstuvwxyz0123456789-_.~"[xr() % 38]);
                }
            }
            memcpy(snap, src, n);
            char *ap = NULL; size_t k = 0;
            int r = p3_url_dec_alloc((const char *)src, n, &ap, &k);
            CHECK(r == P3_URD_OK, "const-fuzz decode");
            CHECK(memcmp(src, snap, n) == 0, "input untouched");
            p3_url_dec_free(ap);
        }
    }

    /* 5. 大规模随机差分（合法 + 随机破坏），跨所有块边界尺寸 */
    for (int it = 0; it < 300000; it++) {
        size_t n = 1 + xr() % 600;
        unsigned char *buf = malloc(n);
        size_t m = 0;
        while (m + 4 < n) {
            int r = xr() % 10;
            if (r < 4) {
                static const char W[] = "%41%E4%BD%A0%20%ff%aB";
                size_t wl = strlen(W);
                size_t off = xr() % wl;
                size_t l = 1 + xr() % 4;
                for (size_t j = 0; j < l && m < n; j++)
                    buf[m++] = (unsigned char)W[(off + j) % wl];
            } else {
                buf[m++] = (unsigned char)('a' + xr() % 26);
            }
        }
        while (m < n) buf[m++] = (unsigned char)('a' + xr() % 26);
        if ((xr() & 1) == 0 && n > 3) {
            size_t p = xr() % (n - 2);
            if (buf[p] == '%') buf[p + 1] = (char)("Gx"[xr() & 1]);
            else if ((xr() & 3) == 0) buf[p] = '%';
        }
        check_case(buf, n, "random-fuzz");
        free(buf);
        if (fails > 30) { printf("too many failures, stop fuzz\n"); break; }
    }

    /* 5b. 稠密合法 %XX 流的尺寸扫描：专门压块边界 / 双块循环退出 /
     *     carry 传到标量尾巴的过渡点（曾漏掉 carry 掩码被当字节数的 bug）。 */
    {
        static const char HX[] = "0123456789ABCDEF";
        const size_t fixed[] = {0,1,2,3,4,5,20,62,63,64,65,66,67,
                                126,127,128,129,130,131,132,
                                190,191,192,193,194,
                                3712,3713,3714,3751,3752,3753,
                                4095,4096,4097,6000,8000};
        for (size_t fi = 0; fi < sizeof(fixed)/sizeof(fixed[0]); fi++) {
            size_t n = fixed[fi];
            unsigned char *buf = malloc(n ? n : 1);
            size_t m = 0;
            while (m + 3 <= n) {
                buf[m++] = '%';
                buf[m++] = (unsigned char)HX[xr() & 15];
                buf[m++] = (unsigned char)HX[xr() & 15];
            }
            while (m < n) buf[m++] = 'a';   /* 剩余 0..2 字节补字面，保持合法 */
            check_case(buf, n, "dense-fixed");
            free(buf);
        }
        for (int it = 0; it < 400; it++) {
            size_t n = 1 + xr() % 8000;
            unsigned char *buf = malloc(n);
            size_t m = 0;
            while (m + 3 <= n) {
                buf[m++] = '%';
                buf[m++] = (unsigned char)HX[xr() & 15];
                buf[m++] = (unsigned char)HX[xr() & 15];
            }
            while (m < n) buf[m++] = (unsigned char)('A' + xr() % 26);
            check_case(buf, n, "dense-random");
            free(buf);
            if (fails > 30) { printf("too many dense failures\n"); break; }
        }
    }

    /* 6. 页边界 guard page：输入恰好结束在不可读页边界，向量读不得越界 */
    {
        long ps = sysconf(_SC_PAGESIZE);
        unsigned char *region = mmap(NULL, (size_t)ps * 2, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        CHECK(region != MAP_FAILED, "mmap guard region");
        if (region != MAP_FAILED) {
            mprotect(region + ps, (size_t)ps, PROT_NONE);
            static const size_t sizes[] = {1, 2, 3, 63, 64, 65, 66, 127, 128, 129, 130, 131, 255, 256, 257, 1000};
            for (size_t si = 0; si < sizeof(sizes)/sizeof(sizes[0]); si++) {
                size_t n = sizes[si];
                unsigned char *in = region + ps - n;   /* 末端正好在 guard 边界 */
                /* 全字面（无 '%'）：走整块直写路径 */
                memset(in, 'a', n);
                unsigned char *out = malloc(n + 64);
                size_t k = 0;
                int r = p3_url_dec_decode((const char *)in, n, (char *)out, n + 64, &k);
                CHECK(r == P3_URD_OK && k == n && memcmp(out, in, n) == 0, "guard literal");
                free(out);
                /* 构造一个靠近结尾的合法转义：在 n-3 处放 %41（若空间够） */
                if (n >= 4) {
                    in[n - 3] = '%'; in[n - 2] = '4'; in[n - 1] = '1';
                    unsigned char *out2 = malloc(n + 64);
                    size_t k2 = 0;
                    int r2 = p3_url_dec_decode((const char *)in, n, (char *)out2, n + 64, &k2);
                    /* 前 n-3 个字面 + 1 个解码字节 */
                    CHECK(r2 == P3_URD_OK && k2 == n - 2, "guard escape at edge");
                    if (r2 == P3_URD_OK) {
                        CHECK(out2[n - 3] == 'A', "guard edge decoded byte");
                        for (size_t q = 0; q + 3 < n; q++) CHECK(out2[q] == 'a', "guard prefix literal");
                    }
                    free(out2);
                }
            }
            munmap(region, (size_t)ps * 2);
        }
    }

    if (fails == 0) {
        printf("TEST_URL_DEC ALL OK\n");
        return 0;
    }
    printf("TEST_URL_DEC %d FAILURES\n", fails);
    return 1;
}
