/*
 * p3_hash_fnv_len / p3_hash_fnv_batch 堆占用验证（任务 R7）。
 *
 * 链接期拦截 malloc/calloc/realloc/free，统计被测调用窗口内的：
 *   - 分配次数、累计字节、最大单块
 *
 * 合格标准（所有档位，含 1 MiB 单串与总计约 1 MiB 的批量）：
 *   分配次数 == 0 且最大块 == 0
 * 即哈希算法只使用一个 unsigned 状态和调用方提供的数组，
 * 堆占用为 O(0)，自然不随串长增长。输入缓冲由本测试在窗口外分配。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include "perf3.h"

static long g_alloc_count = 0;
static long g_total_bytes = 0;
static size_t g_max_block = 0;
static int g_tracking = 0;

/* 真实分配器符号（glibc 提供 __libc_* 兜底，避免 dlsym 自循环）。 */
extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void __libc_free(void *);

void *malloc(size_t n) {
    if (g_tracking) {
        g_alloc_count++;
        g_total_bytes += (long)n;
        if (n > g_max_block) g_max_block = n;
    }
    return __libc_malloc(n);
}
void *calloc(size_t a, size_t b) {
    size_t n = a * b;
    if (g_tracking) {
        g_alloc_count++;
        g_total_bytes += (long)n;
        if (n > g_max_block) g_max_block = n;
    }
    return __libc_calloc(a, b);
}
void *realloc(void *p, size_t n) {
    if (g_tracking) {
        g_alloc_count++;
        g_total_bytes += (long)n;
        if (n > g_max_block) g_max_block = n;
    }
    return __libc_realloc(p, n);
}
void free(void *p) { __libc_free(p); }

static unsigned fnv_ref(const unsigned char *p, size_t n) {
    unsigned h = P3_FNV1A_OFFSET_BASIS_32;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= P3_FNV1A_PRIME_32; }
    return h;
}

static int check_single(size_t n) {
    unsigned char *s = (unsigned char *)malloc(n ? n : 1);   /* 窗口外 */
    for (size_t i = 0; i < n; i++) s[i] = (unsigned char)(i * 31 + 7);

    g_alloc_count = 0; g_total_bytes = 0; g_max_block = 0;
    g_tracking = 1;
    unsigned got = p3_hash_fnv_len(s, n);                    /* 被测窗口 */
    g_tracking = 0;

    unsigned want = fnv_ref(s, n);
    int correct = (got == want);
    int no_alloc = (g_alloc_count == 0 && g_max_block == 0);
    printf("single n=%-8zu allocs=%-3ld maxblock=%-6zu correct=%s => %s\n",
           n, g_alloc_count, g_max_block, correct ? "yes" : "NO",
           (correct && no_alloc) ? "PASS" : "FAIL");
    free(s);
    return correct && no_alloc;
}

static int check_batch(void) {
    enum { N = 128 };
    const char *ptrs[N];
    size_t lens[N];
    unsigned out[N];
    unsigned char *stores[N];
    size_t total = 0;

    /* 128 条 × 8 KiB = 1 MiB 总载荷；缓冲全部在窗口外准备 */
    for (int i = 0; i < N; i++) {
        size_t n = 8192;
        unsigned char *b = (unsigned char *)malloc(n);
        for (size_t j = 0; j < n; j++) b[j] = (unsigned char)((i * 13 + j * 7) & 0xff);
        stores[i] = b;
        ptrs[i] = (const char *)b;
        lens[i] = n;
        total += n;
    }

    g_alloc_count = 0; g_total_bytes = 0; g_max_block = 0;
    g_tracking = 1;
    p3_hash_fnv_batch(ptrs, lens, out, N);                   /* 被测窗口 */
    g_tracking = 0;

    int correct = 1;
    for (int i = 0; i < N; i++)
        if (out[i] != fnv_ref((const unsigned char *)ptrs[i], lens[i])) correct = 0;
    int no_alloc = (g_alloc_count == 0 && g_max_block == 0);
    printf("batch  nstr=%-4d total=%-8zu allocs=%-3ld maxblock=%-6zu correct=%s => %s\n",
           N, total, g_alloc_count, g_max_block, correct ? "yes" : "NO",
           (correct && no_alloc) ? "PASS" : "FAIL");
    for (int i = 0; i < N; i++) free(stores[i]);
    return correct && no_alloc;
}

int main(void) {
    setbuf(stdout, NULL);
    int ok = 1;
    size_t sizes[] = {0, 1, 16, 256, 4096, 100000, 1048576};
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
        ok &= check_single(sizes[i]);
    ok &= check_batch();
    printf("\n%s\n", ok ? "ALL PASS" : "SOME FAILURE");
    return ok ? 0 : 1;
}
