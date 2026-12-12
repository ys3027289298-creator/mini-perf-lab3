/*
 * test_center.c —— 居中补字符模块的正确性测试。
 *
 * 逐条核对任务书五条硬约束：
 *   R1  n < width 时结果总长 == width；
 *   R2  左右填充数之差 <= 1（本模块约定奇数时左边多一个）；
 *   R3  n > width 时原样返回，绝不截断；
 *   R4  width == 0 且输入为空时返回空串；
 *   R5  性能在 tests/bench_center.c（CTRBENCH 口径）。
 * 另覆盖：逐字节内容、非空格/高位字节填充、内嵌 NUL、探路与 ENOSPC、
 * 原地（out == s）两种路径、alloc 精确尺寸、输入不被修改、
 * 输入/输出双侧 guard page（越界读写立即可决死）。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <sys/mman.h>
#include "p3_center.h"

static unsigned long g_checks = 0;
static unsigned long g_fail = 0;

#define CHECK(cond, ...) do { \
    g_checks++; \
    if (!(cond)) { g_fail++; \
        printf("FAIL %s:%d: ", __FILE__, __LINE__); \
        printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* 独立写法的逐字节 oracle：与内核同约定（奇数填充左边多一个）。 */
static size_t oracle(const unsigned char *s, size_t n, size_t w,
                     unsigned char f, unsigned char *out) {
    size_t k = 0;
    if (n >= w) {
        for (size_t i = 0; i < n; i++) out[k++] = s[i];
    } else {
        size_t total = w - n, L = (total + 1) / 2;
        for (size_t i = 0; i < L; i++) out[k++] = f;
        for (size_t i = 0; i < n; i++) out[k++] = s[i];
        for (size_t i = 0; i < total - L; i++) out[k++] = f;
    }
    out[k] = 0;
    return k;
}

static unsigned rng_state = 20261212u;
static unsigned xr(void) {
    rng_state = rng_state * 1103515245u + 12345u;
    return rng_state >> 16;
}

/* 对一组 (s, n, width, fill) 全维度核对内核输出。 */
static void verify_one(const char *s, size_t n, size_t w, char fill) {
    size_t k = n >= w ? n : w;
    unsigned char *want = malloc(k + 1);
    unsigned char *got = malloc(k + 1 + 16);   /* 后面 16 字节金丝雀 */
    unsigned char *in_copy = malloc(n ? n : 1);
    memcpy(in_copy, s, n);
    size_t want_k = oracle((const unsigned char *)s, n, w,
                           (unsigned char)fill, want);
    CHECK(want_k == k, "oracle k=%zu 期望 %zu", want_k, k);

    /* 探路：out == NULL 只报长度 */
    size_t probe = 0;
    int rc = p3_center_n(s, n, w, fill, NULL, 0, &probe);
    CHECK(rc == P3_CTR_OK && probe == k, "探路 rc=%d k=%zu 期望 %zu", rc, probe, k);
    CHECK(p3_center_length(n, w) == k, "length(%zu,%zu) != %zu", n, w, k);

    /* 容量不足：报 ENOSPC 且仍给出精确 k */
    if (k > 0) {
        size_t got_len = 0;
        rc = p3_center_n(s, n, w, fill, (char *)got, k, &got_len); /* 差 1 字节 */
        CHECK(rc == P3_CTR_ENOSPC && got_len == k,
              "ENOSPC 路径 rc=%d k=%zu 期望 %zu", rc, got_len, k);
    }

    /* 正常路径：金丝雀 + 逐字节对账 */
    memset(got, 0xA5, k + 1 + 16);
    size_t got_len = 0;
    rc = p3_center_n(s, n, w, fill, (char *)got, k + 1, &got_len);
    CHECK(rc == P3_CTR_OK && got_len == k, "rc=%d len=%zu 期望 k=%zu", rc, got_len, k);
    CHECK(got[k] == 0, "out[k] 不是 NUL (k=%zu)", k);
    CHECK(memcmp(got, want, k + 1) == 0, "逐字节对账失败 n=%zu w=%zu", n, w);
    for (size_t i = 0; i < 16; i++)
        CHECK(got[k + 1 + i] == 0xA5, "金丝雀被踩 k=%zu off=%zu", k, i);

    /* R1：总长 == 目标（n < w 时 k == w） */
    if (n < w) CHECK(got_len == w, "R1: n=%zu w=%zu 总长 %zu", n, w, got_len);

    /* R2：左右填充数之差 <= 1，且与本模块“左多”约定一致。
     * 不能用“扫连续 fill 计数”：n==0 或内容本身以 fill 开头/结尾时
     * 左右无法区分，改为按精确位置核对。 */
    if (n < w) {
        size_t total = w - n, el = (total + 1) / 2, er = total - el;
        CHECK(el <= er + 1 && er <= el + 1, "R2: 左右差 > 1");
        int lok = 1, rok = 1;
        for (size_t i = 0; i < el; i++) if (got[i] != (unsigned char)fill) lok = 0;
        for (size_t i = 0; i < er; i++) if (got[k - 1 - i] != (unsigned char)fill) rok = 0;
        CHECK(lok && rok, "R2: 两端填充错位 n=%zu w=%zu", n, w);
        CHECK(memcmp(got + el, s, n) == 0, "中段 != 输入 n=%zu w=%zu", n, w);
    }

    /* R3：n > w 时原样返回 */
    if (n > w) CHECK(memcmp(got, s, n) == 0 && got_len == n,
                     "R3: n=%zu w=%zu 被截断或改动", n, w);

    /* 输入不被修改 */
    CHECK(memcmp(s, in_copy, n) == 0, "输入被修改 n=%zu w=%zu", n, w);

    free(want); free(got); free(in_copy);
}

static void test_rules_edge(void) {
    char out[128];
    /* R4：width == 0，空输入 -> 空串 */
    memset(out, 'x', sizeof out);
    size_t k = 999;
    int rc = p3_center_cstr("", 0, ' ', out, sizeof out, &k);
    CHECK(rc == P3_CTR_OK && k == 0 && out[0] == 0, "R4: 空输入零宽 -> 空串");
    /* width == 0 且 n > 0：按 R3 原样返回（与 Python str.center 一致） */
    rc = p3_center_cstr("abc", 0, ' ', out, sizeof out, &k);
    CHECK(rc == P3_CTR_OK && k == 3 && memcmp(out, "abc", 4) == 0,
          "R3/R4: n=3 w=0 应原样返回");

    /* 叙事三连：40 对、39 左边不少、>40 不截断 */
    char s[64];
    memset(s, 'a', 41); s[41] = 0;                             /* n = 41 > 40 */
    rc = p3_center_cstr(s, 40, ' ', out, sizeof out, &k);
    CHECK(rc == P3_CTR_OK && k == 41 && memcmp(out, s, 42) == 0,
          "n=41: 原样返回不截断, k=%zu", k);
    s[40] = 0;                                                  /* n == w */
    rc = p3_center_cstr(s, 40, ' ', out, sizeof out, &k);
    CHECK(rc == P3_CTR_OK && k == 40 && memcmp(out, s, 41) == 0, "n==w 原样");
    s[39] = 0;                                                  /* n = 39 */
    rc = p3_center_cstr(s, 40, ' ', out, sizeof out, &k);
    CHECK(rc == P3_CTR_OK && k == 40 && out[0] == ' ' &&
          memcmp(out + 1, s, 39) == 0 && out[40] == 0,
          "n=39: 左边补一个、右边不补（左多约定）, k=%zu", k);
}

static void test_dense(void) {
    char s[80];
    for (size_t i = 0; i < sizeof s; i++) s[i] = (char)('a' + i % 26);
    for (size_t n = 0; n <= 70; n++)
        for (size_t w = 0; w <= 80; w++)
            verify_one(s, n, w, ' ');
}

static void test_random(void) {
    unsigned char s[320];
    for (int t = 0; t < 200000; t++) {
        size_t n = xr() % 300;
        size_t w = xr() % 320;
        char fills[4] = {' ', '*', '\t', (char)0xFF};
        char f = fills[xr() % 4];
        for (size_t i = 0; i < n; i++) s[i] = (unsigned char)(xr() & 0xFF);
        verify_one((const char *)s, n, w, f);
    }
}

static void test_inplace(void) {
    /* 原地扩张（out == s，n < w）：先搬中段再填两端，不得自踩 */
    for (size_t n = 0; n <= 40; n++) {
        for (size_t w = n; w <= 60; w++) {
            char buf[128], ref[128];
            for (size_t i = 0; i < n; i++) buf[i] = ref[i] = (char)('a' + i % 26);
            size_t k1 = 0, k2 = 0;
            int r1 = p3_center_n(buf, n, w, ' ', buf, sizeof buf, &k1);
            int r2 = p3_center_n(ref, n, w, ' ', NULL, 0, &k2);
            char *exp = malloc(k2 + 1);
            int r3 = p3_center_n(ref, n, w, ' ', exp, k2 + 1, &k2);
            CHECK(r1 == P3_CTR_OK && r2 == P3_CTR_OK && r3 == P3_CTR_OK &&
                  k1 == k2 && memcmp(buf, exp, k2 + 1) == 0,
                  "原地扩张不一致 n=%zu w=%zu", n, w);
            free(exp);
        }
    }
    /* 原路返回路径原地（n >= w, out == s） */
    char buf[64];
    strcpy(buf, "0123456789");
    size_t k = 0;
    int rc = p3_center_n(buf, 10, 4, ' ', buf, sizeof buf, &k);
    CHECK(rc == P3_CTR_OK && k == 10 && memcmp(buf, "0123456789", 11) == 0,
          "原地原样路径被改动");
}

static void test_alloc(void) {
    const char *s = "hello center";
    char *out = NULL;
    size_t k = 0;
    int rc = p3_center_alloc(s, strlen(s), 40, ' ', &out, &k);
    CHECK(rc == P3_CTR_OK && out && k == 40 && strlen(out) == 40,
          "alloc: k=%zu", k);
    size_t L = 0;
    while (L < k && out[L] == ' ') L++;
    CHECK(L == 14 && memcmp(out + L, s, strlen(s)) == 0, "alloc 内容错位 L=%zu", L);
    p3_center_free(out);
    /* 空输入 + 零宽 -> 空串，仍精确分配 1 字节 */
    out = NULL;
    rc = p3_center_alloc("", 0, 0, ' ', &out, &k);
    CHECK(rc == P3_CTR_OK && out && k == 0 && out[0] == 0, "alloc 空串");
    p3_center_free(out);
}

static void test_guard_pages(void) {
    long pg = sysconf(_SC_PAGESIZE);
    /* 输出侧：out + k + 1 正好顶到 PROT_NONE 页，多写一字节即死 */
    unsigned char *base = mmap(NULL, (size_t)pg * 2, PROT_READ | PROT_WRITE,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(base != MAP_FAILED, "mmap 失败");
    mprotect(base + pg, (size_t)pg, PROT_NONE);
    const char *s = "guard-page-check";
    size_t n = strlen(s);
    for (size_t w = n; w <= n + 33; w++) {
        size_t k = w;
        unsigned char *out = base + pg - (k + 1);
        size_t got = 0;
        int rc = p3_center_n(s, n, w, ' ', (char *)out, k + 1, &got);
        CHECK(rc == P3_CTR_OK && got == k && out[k] == 0, "guard 输出 k=%zu", k);
    }
    munmap(base, (size_t)pg * 2);

    /* 输入侧：输入结尾顶到 PROT_NONE 页，多读一字节即死 */
    base = mmap(NULL, (size_t)pg * 2, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(base != MAP_FAILED, "mmap 失败");
    mprotect(base + pg, (size_t)pg, PROT_NONE);
    unsigned char *in = base + pg - n;
    memcpy(in, s, n);   /* 注意：不放 NUL，显式长度，防 strlen 越界 */
    char out[128];
    size_t got = 0;
    int rc = p3_center_n((const char *)in, n, 40, ' ', out, sizeof out, &got);
    CHECK(rc == P3_CTR_OK && got == 40, "guard 输入 n=%zu got=%zu", n, got);
    munmap(base, (size_t)pg * 2);
}

int main(void) {
    setbuf(stdout, NULL);
    test_rules_edge();
    test_dense();
    test_random();
    test_inplace();
    test_alloc();
    test_guard_pages();
    printf("center: %lu checks, %lu failed\n", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
