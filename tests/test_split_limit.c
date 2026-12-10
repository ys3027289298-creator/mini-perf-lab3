/*
 * test_split_limit.c —— p3_split_limited_ends 的 C 侧验收。
 *
 * 覆盖：
 *   - 固定边界用例（空串、单字符、首尾/连续分隔符、cap=1、cap>自然段数）；
 *   - 字母表 {a,','} 长度 0..8 的全枚举 × 所有上限，与独立逐段参考对照；
 *   - 确定性随机模糊（多种分隔符、二进制字节），公开入口(AVX/分发)与标量
 *     实现的输出逐条一致；
 *   - 段跨度拼回原串（sep 连接）恒等；
 *   - C 直接调用计时：四段档与二十万段档（只报告 + 宽松硬门）；
 *   - 内核零堆分配：反复调用前后 mallinfo2 的 uordblks 增量为 0。
 *
 * 编译由 Makefile 完成：make test 会运行本程序。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <malloc.h>

#include "split_limit.h"

static int g_failures = 0;
static int g_checks = 0;

#define CHECK(cond, ...) do { \
    g_checks++; \
    if (!(cond)) { \
        g_failures++; \
        printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); \
        printf("\n"); \
    } \
} while (0)

static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

/* 独立参考：最直白的“逐段取”写法 —— 按顺序找分隔符，前 M-1 个分隔符
 * 的位置就是各切点段的结束偏移，末段一律结束于串尾 n。 */
static size_t oracle_ends(const char *s, size_t n, char sep, size_t M,
                          uint32_t *ends, size_t cap) {
    size_t cuts = 0;
    for (size_t i = 0; i < n && cuts < M - 1 && cuts < cap; i++) {
        if (s[i] == sep) {
            ends[cuts++] = (uint32_t)i;
        }
    }
    if (cuts < cap) ends[cuts] = (uint32_t)n;
    return cuts + 1;
}

/* 结构不变量：每个切点结束位置上确实是分隔符，下一段起点 = 切点+1，
 * 末段结束于 n —— 于是用切点分隔符把各段拼回去必然等于原串。 */
static int reconstruct_ok(const char *s, size_t n, unsigned char sep,
                           const uint32_t *ends, size_t k) {
    if (k == 0 || ends[k - 1] != (uint32_t)n) return 0;
    for (size_t i = 1; i < k; i++) {
        size_t cut = ends[i - 1];
        if (cut >= n) return 0;
        if ((unsigned char)s[cut] != sep) return 0;
        if ((size_t)ends[i] < cut + 1) return 0;
    }
    return 1;
}

static void check_case(const char *s, size_t n, unsigned char sep, size_t M) {
    uint32_t e1[1024], e2[1024];
    memset(e1, 0xAA, sizeof e1);
    memset(e2, 0xBB, sizeof e2);
    size_t k1 = p3_split_limited_ends(s, n, sep, M, e1, 1024);
    size_t k2 = p3_split_limited_ends_scalar(s, n, sep, M, e2, 1024);
    CHECK(k1 == k2, "k mismatch n=%zu M=%zu pub=%zu scalar=%zu", n, M, k1, k2);
    CHECK(k1 >= 1 && k1 <= M, "k out of range: k=%zu M=%zu", k1, M);
    for (size_t i = 0; i < k1; i++)
        CHECK(e1[i] == e2[i], "ends mismatch i=%zu pub=%u scalar=%u",
              i, e1[i], e2[i]);
    CHECK(reconstruct_ok(s, n, sep, e1, k1), "reconstruct failed n=%zu M=%zu", n, M);

    /* 与独立 oracle 对照（oracle 只在容量足够时有效）。 */
    uint32_t eo[1024];
    size_t ko = oracle_ends(s, n, (char)sep, M, eo, 1024);
    CHECK(ko == k1, "oracle k mismatch n=%zu M=%zu oracle=%zu got=%zu", n, M, ko, k1);
    for (size_t i = 0; i < k1; i++)
        CHECK(eo[i] == e1[i], "oracle end mismatch i=%zu o=%u g=%u", i, eo[i], e1[i]);
}

int main(void) {
    setbuf(stdout, NULL);

    /* ---- 固定用例（与 Python 测试同一批语义锚点） ---- */
    struct { const char *s; unsigned char sep; size_t M; } fixed[] = {
        {"", ',', 4}, {"", ',', 1}, {"a", ',', 4}, {"abc", ',', 4},
        {"a,b,c,d", ',', 4}, {"a,b,c,d,e", ',', 4}, {"a,b,c,d,e", ',', 3},
        {"a,b", ',', 4}, {"a,b", ',', 1}, {"a,,b", ',', 2},
        {",a,b", ',', 2}, {"a,b,", ',', 2}, {"a,b,c,d,e,f", ',', 4},
        {"a;b;c", ';', 2}, {"a|b|c|d", '|', 3}, {"x\ny\nz", '\n', 2},
        {"\x00a\x00b", '\x00', 2},
    };
    for (size_t i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
        check_case(fixed[i].s, strlen(fixed[i].s), fixed[i].sep, fixed[i].M);

    /* ---- 全枚举：长度 0..8，字母表 {'a',','}，所有上限 ---- */
    for (int len = 0; len <= 8; len++) {
        size_t total = 1u << len;
        char *buf = (char *)malloc((size_t)len + 1);
        for (size_t mask = 0; mask < total; mask++) {
            for (int j = 0; j < len; j++)
                buf[j] = (mask & (1u << j)) ? ',' : 'a';
            buf[len] = 0;
            for (size_t M = 1; M <= (size_t)len + 2; M++)
                check_case(buf, (size_t)len, ',', M);
        }
        free(buf);
    }

    /* ---- 确定性随机模糊（含二进制与多分隔符） ---- */
    unsigned rng = 0x517cc1b7u;
    for (int it = 0; it < 20000; it++) {
        rng = rng * 1664525u + 1013904223u;
        size_t n = rng % 200;
        unsigned char sep = (unsigned char)(" ,;|\n\t~"[rng % 8]);
        unsigned char *buf = (unsigned char *)malloc(n ? n : 1);
        for (size_t i = 0; i < n; i++) {
            rng = rng * 1664525u + 1013904223u;
            unsigned r = (unsigned)(rng >> 16) & 0xff;
            buf[i] = (r % 7 == 0) ? sep : (unsigned char)('a' + (r % 26));
        }
        size_t M = 1 + (rng % (n + 3));
        check_case((const char *)buf, n, sep, M);
        free(buf);
    }

    /* ---- 二十万段规模正确性（k%d 生成，与 bench 同构造） ---- */
    enum { NSEG = 200000 };
    size_t cap_big = NSEG;
    uint32_t *ebig = (uint32_t *)malloc(cap_big * sizeof(uint32_t));
    char *big = (char *)malloc(8 * (size_t)NSEG + (size_t)NSEG);
    size_t off = 0;
    for (int i = 0; i < NSEG; i++) {
        int w = sprintf(big + off, "k%d", i);
        off += (size_t)w;
        if (i + 1 < NSEG) big[off++] = ',';
    }
    big[off] = 0;
    size_t nbig = off;
    size_t kb = p3_split_limited_ends(big, nbig, ',', NSEG, ebig, cap_big);
    CHECK(kb == NSEG, "200k k=%zu", kb);
    CHECK(ebig[0] == 2 && ebig[1] == 5 && ebig[2] == 8, "first ends %u %u %u",
          ebig[0], ebig[1], ebig[2]);
    CHECK(ebig[NSEG - 1] == (uint32_t)nbig, "last end=%u n=%zu", ebig[NSEG - 1], nbig);
    CHECK(reconstruct_ok(big, nbig, ',', ebig, kb), "200k reconstruct");

    /* cap=4 打在 20 万自然段上：只应扫前缀即可早停，尾段收底 */
    uint32_t e4[4];
    size_t k4 = p3_split_limited_ends(big, nbig, ',', 4, e4, 4);
    CHECK(k4 == 4, "cap4 k=%zu", k4);
    CHECK(e4[0] == 2 && e4[1] == 5 && e4[2] == 8 && e4[3] == (uint32_t)nbig,
          "cap4 ends=%u,%u,%u,%u n=%zu", e4[0], e4[1], e4[2], e4[3], nbig);
    CHECK(reconstruct_ok(big, nbig, ',', e4, k4), "cap4 reconstruct");

    /* ---- 计时（C 直接调用，best-of-batch；硬门留足余量） ---- */
    const char *s4 = "k0,k1,k2,k3";
    uint32_t e4t[4];
    volatile size_t sink = 0;
    for (int i = 0; i < 100000; i++)
        sink += p3_split_limited_ends(s4, 11, ',', 4, e4t, 4);
    double best4 = 1e18;
    for (int r = 0; r < 50; r++) {
        int K = 20000;
        double t0 = now_ns();
        for (int i = 0; i < K; i++)
            sink += p3_split_limited_ends(s4, 11, ',', 4, e4t, 4);
        double per = (now_ns() - t0) / K;
        if (per < best4) best4 = per;
    }
    printf("time  4 segments  C-direct best = %.1f ns/call\n", best4);
    CHECK(best4 < 1000.0, "4-seg C direct too slow: %.1f ns", best4);

    for (int i = 0; i < 5; i++)
        sink += p3_split_limited_ends(big, nbig, ',', NSEG, ebig, cap_big);
    double bestBig = 1e18;
    for (int r = 0; r < 9; r++) {
        double t0 = now_ns();
        sink += p3_split_limited_ends(big, nbig, ',', NSEG, ebig, cap_big);
        double per = now_ns() - t0;
        if (per < bestBig) bestBig = per;
    }
    printf("time  200000 seg  C-direct best = %.1f us/call (n=%zu)\n",
           bestBig / 1000.0, nbig);
    CHECK(bestBig < 400000.0, "200k C direct too slow: %.1f us", bestBig / 1000.0);

    /* ---- 零堆增长：内核不 malloc ---- */
    struct mallinfo2 mi0 = mallinfo2();
    for (int i = 0; i < 2000; i++)
        sink += p3_split_limited_ends(big, nbig, ',', NSEG, ebig, cap_big);
    struct mallinfo2 mi1 = mallinfo2();
    printf("heap  uordblks delta after 2000 kernel calls = %zu B\n",
           mi1.uordblks - mi0.uordblks);
    CHECK(mi1.uordblks == mi0.uordblks, "kernel grew heap: %zu -> %zu",
          mi0.uordblks, mi1.uordblks);

    /* ---- 调用账本 ---- */
    p3_split_limit_stats_reset();
    p3_split_limited_ends(s4, 11, ',', 4, e4t, 4);
    p3_split_limited_ends(big, nbig, ',', 4, e4, 4);
    uint64_t calls = 0, bytes = 0;
    p3_split_limit_stats(&calls, &bytes);
    CHECK(calls == 2 && bytes == (uint64_t)(11 + nbig),
          "stats calls=%llu bytes=%llu",
          (unsigned long long)calls, (unsigned long long)bytes);

    free(ebig);
    free(big);

    printf("\nC split_limit: %d checks, %d failures (sink=%zu)\n",
           g_checks, g_failures, (size_t)sink);
    return g_failures ? 1 : 0;
}
