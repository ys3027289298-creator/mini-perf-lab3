/*
 * p3_hash_fnv_len / p3_hash_fnv_batch 验收（长串单遍哈希任务）。
 *
 * 逐条对应任务约束：
 *   R4 结果与逐字节参考实现完全一致（标准向量 + 边界长度 + 全字节值 + 随机）
 *   R5 空串 == FNV 偏移基值 2166136261
 *   R6 算的期间只走一遍串：guard page 测试把数据贴在页尾、次页 PROT_NONE，
 *      任何越界预扫都会立刻 SIGSEGV；核心函数体内无 strlen 另由
 *      tests/test_hash_py.py 做源码结构断言
 *   R1 批量接口一次调用处理整批，结果与单条核心 / oracle 逐条对账
 * 性能档位在 bench/bench_hash_accept.py 与 tests/bench_hash_c.c。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <sys/mman.h>
#include <unistd.h>
#include "perf3.h"

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s\n", msg); failures++; } \
} while (0)

/* 独立的逐字节参考：最直白的一轮循环，只用于对账，不参与被测实现。 */
static unsigned fnv_ref(const unsigned char *p, size_t n) {
    unsigned h = P3_FNV1A_OFFSET_BASIS_32;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= P3_FNV1A_PRIME_32;
    }
    return h;
}

static unsigned rng_state = 0x12345678u;
static unsigned rng_next(void) {
    rng_state = rng_state * 1664525u + 1013904223u;
    return rng_state;
}

/* R5 + 已知 FNV-1a 32 向量（常量由独立 Python oracle 预先核对）。 */
static void test_vectors_and_empty(void) {
    unsigned empty = p3_hash_fnv_len((const unsigned char *)"", 0);
    printf("empty -> %u (0x%08x), offset basis = %u\n",
           empty, empty, P3_FNV1A_OFFSET_BASIS_32);
    CHECK(empty == 2166136261u, "R5 空串必须返回偏移基值 2166136261");

    CHECK(p3_hash_fnv_len((const unsigned char *)"a", 1) == 0xe40c292cu,
          "FNV vector \"a\"");
    CHECK(p3_hash_fnv_len((const unsigned char *)"abc", 3) == 0x1a47e90bu,
          "FNV vector \"abc\"");
    CHECK(p3_hash_fnv_len((const unsigned char *)"hello world", 11) == 0xd58b3fa7u,
          "FNV vector \"hello world\"");

    /* 旧 NUL 结尾 ABI 与新核心必须逐位一致 */
    CHECK(p3_hash_fnv("") == 2166136261u, "p3_hash_fnv(\"\") 也是偏移基值");
    CHECK(p3_hash_fnv("a") == 0xe40c292cu, "p3_hash_fnv(\"a\") 与向量一致");
    CHECK(p3_hash_fnv("abc") == 0x1a47e90bu, "p3_hash_fnv(\"abc\") 与核心一致");
    printf("R5/vectors: ok\n");
}

/* R4：边界长度、随机全字节、前缀、0x00/0xff 等。 */
static void test_against_oracle(void) {
    static const size_t sizes[] = {
        0, 1, 2, 3, 4, 5, 7, 8, 15, 16, 31, 32, 33, 63, 64, 65,
        127, 128, 255, 256, 257, 1023, 1024, 4095, 4096, 65535, 65536, 100000
    };
    size_t maxn = 100000;
    unsigned char *buf = (unsigned char *)malloc(maxn);
    CHECK(buf != NULL, "oracle test buffer");
    if (!buf) return;

    for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
        size_t n = sizes[si];
        for (size_t i = 0; i < n; i++) buf[i] = (unsigned char)(rng_next() >> 24);
        unsigned got = p3_hash_fnv_len(buf, n);
        unsigned want = fnv_ref(buf, n);
        if (got != want) {
            printf("FAIL: random n=%zu got=%08x want=%08x\n", n, got, want);
            failures++;
        }
        if (n >= 3) {
            unsigned g2 = p3_hash_fnv_len(buf, n - 1);
            unsigned w2 = fnv_ref(buf, n - 1);
            if (g2 != w2) {
                printf("FAIL: prefix n=%zu got=%08x want=%08x\n", n - 1, g2, w2);
                failures++;
            }
        }
    }

    /* 0..255 每个字节值都出现，且换多轮（含与轮次相关的异或） */
    for (int round = 0; round < 8; round++) {
        for (int i = 0; i < 256; i++)
            buf[i] = (unsigned char)(i ^ (round * 37));
        unsigned got = p3_hash_fnv_len(buf, 256);
        unsigned want = fnv_ref(buf, 256);
        CHECK(got == want, "full byte-value range mismatch");
    }

    /* 长度显式 API 必须正确处理嵌在中间的 NUL（c-string API 做不到） */
    static const unsigned char embedded_nul[] = {'a', 0, 'b', 0, 'c', 0xff};
    CHECK(p3_hash_fnv_len(embedded_nul, sizeof embedded_nul)
          == fnv_ref(embedded_nul, sizeof embedded_nul), "embedded NUL case");

    free(buf);
    printf("R4 oracle cross-check (boundary/random/full-byte/embedded-NUL): ok\n");
}

/* 旧 c-string 入口在无 NUL 随机串上与 oracle 对账。 */
static void test_legacy_cstr(void) {
    char *s = (char *)malloc(512);
    CHECK(s != NULL, "cstr buffer");
    if (!s) return;
    for (int t = 0; t < 300; t++) {
        size_t n = (size_t)(rng_next() % 400);
        for (size_t i = 0; i < n; i++) {
            char c;
            do { c = (char)(rng_next() >> 24); } while (c == 0);
            s[i] = c;
        }
        s[n] = 0;
        CHECK(p3_hash_fnv(s) == fnv_ref((unsigned char *)s, n),
              "legacy p3_hash_fnv c-string mismatch");
    }
    free(s);
    printf("R4 legacy p3_hash_fnv over 300 NUL-free random strings: ok\n");
}

/* R6 动态证据：数据贴在第一页末尾，第二页 PROT_NONE。
 * 被测函数若额外做一次无界 strlen 预扫，读到页外即 SIGSEGV；
 * 有界单循环只访问 [p, p+n)，而该区间末尾正好是页边界。 */
static void test_guard_page_no_overread(void) {
    long pg = sysconf(_SC_PAGESIZE);
    if (pg < 0) { printf("guard-page test skipped (no _SC_PAGESIZE)\n"); return; }
    size_t page = (size_t)pg;
    size_t total = page * 2;
    unsigned char *base = (unsigned char *)mmap(NULL, total,
                                                PROT_READ | PROT_WRITE,
                                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) { printf("guard-page test skipped (mmap failed)\n"); return; }
    if (mprotect(base + page, page, PROT_NONE) != 0) {
        printf("guard-page test skipped (mprotect failed)\n");
        munmap(base, total);
        return;
    }

    static const size_t lens[] = {1, 2, 7, 63, 100, 4095};
    for (size_t k = 0; k < sizeof(lens) / sizeof(lens[0]); k++) {
        size_t n = lens[k];
        unsigned char *p = base + page - n;   /* [p, p+n) 恰好止于页尾 */
        for (size_t i = 0; i < n; i++)
            p[i] = (unsigned char)('A' + (i % 26));   /* 全程无 NUL */
        unsigned got = p3_hash_fnv_len(p, n);
        unsigned want = fnv_ref(p, n);
        CHECK(got == want, "guard-page bounded hash mismatch");
    }

    /* n == 整页：占满第一页，同样不得触碰保护页 */
    for (size_t i = 0; i < page; i++) base[i] = (unsigned char)(i & 0xFF);
    CHECK(p3_hash_fnv_len(base, page) == fnv_ref(base, page),
          "guard-page full-page mismatch");

    munmap(base, total);
    printf("R6 guard-page bounded single traversal (no over-read): ok\n");
}

/* R1：批量入口与逐条核心 / oracle 对账，含空串与内嵌 NUL。 */
static void test_batch(void) {
    enum { N = 64 };
    const char *ptrs[N];
    size_t lens[N];
    unsigned out[N];
    unsigned char *store[N];

    for (int i = 0; i < N; i++) {
        size_t n;
        if (i == 0) n = 0;
        else if (i == 1) n = 1;
        else n = (size_t)(rng_next() % 5000);
        unsigned char *b = (unsigned char *)malloc(n ? n : 1);
        CHECK(b != NULL, "batch buffer");
        if (!b) continue;
        for (size_t j = 0; j < n; j++) b[j] = (unsigned char)(rng_next() >> 24);
        if (i % 7 == 0 && n >= 3) { b[0] = 0; b[n - 1] = 0; }  /* 内嵌 NUL */
        store[i] = b;
        ptrs[i] = (const char *)b;
        lens[i] = n;
    }

    p3_hash_fnv_batch(ptrs, lens, out, N);
    for (int i = 0; i < N; i++) {
        unsigned want_core = p3_hash_fnv_len((const unsigned char *)ptrs[i], lens[i]);
        unsigned want_ref = fnv_ref((const unsigned char *)ptrs[i], lens[i]);
        CHECK(out[i] == want_core && out[i] == want_ref, "batch result mismatch");
        free(store[i]);
    }

    /* n == 0 不得解引用任何数组 */
    p3_hash_fnv_batch(NULL, NULL, NULL, 0);
    printf("R1 batch %d strings (incl. empty/embedded-NUL) reconciled: ok\n", N);
}

int main(void) {
    setbuf(stdout, NULL);
    test_vectors_and_empty();
    test_against_oracle();
    test_legacy_cstr();
    test_guard_page_no_overread();
    test_batch();
    if (failures) {
        printf("\n%d 项哈希测试失败\n", failures);
        return 1;
    }
    printf("\n全部 C 哈希验收通过\n");
    return 0;
}
