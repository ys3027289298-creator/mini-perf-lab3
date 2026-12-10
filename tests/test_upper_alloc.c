/*
 * test_upper_alloc.c —— p3_upper 零堆占用验证（任务门 6）。
 *
 * 链接期拦截 malloc/calloc/realloc/free，只在被测调用窗口内计数：
 *   - 分配次数必须为 0（内核与批量入口都不申请堆）；
 *   - 最大块为 0；
 * 调用方自己的工作缓冲在窗口外分配，不计入。
 * 覆盖 0/1/向量边界/1000/1200/24000/1e6/1000001 各档，
 * 并强制 scalar/avx2/avx512 三档内核分别验证。
 * 退出码非 0 即失败。
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include "p3_upper.h"

static long g_alloc_count = 0;
static long g_total_bytes = 0;
static size_t g_max_block = 0;
static int g_tracking = 0;

extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void __libc_free(void *);

void *malloc(size_t n) {
    if (g_tracking) { g_alloc_count++; g_total_bytes += (long)n; if (n > g_max_block) g_max_block = n; }
    return __libc_malloc(n);
}
void *calloc(size_t a, size_t b) {
    size_t n = a * b;
    if (g_tracking) { g_alloc_count++; g_total_bytes += (long)n; if (n > g_max_block) g_max_block = n; }
    return __libc_calloc(a, b);
}
void *realloc(void *p, size_t n) {
    if (g_tracking) { g_alloc_count++; g_total_bytes += (long)n; if (n > g_max_block) g_max_block = n; }
    return __libc_realloc(p, n);
}
void free(void *p) { __libc_free(p); }

static int check_inplace(size_t n, const char *core) {
    p3_upper_set_core(core);
    char *s = (char *)malloc(n + 1);          /* 工作缓冲：窗口外 */
    for (size_t i = 0; i < n; i++) s[i] = (char)('a' + (i % 26));
    s[n] = 0;

    g_alloc_count = 0; g_total_bytes = 0; g_max_block = 0;
    g_tracking = 1;
    p3_upper_inplace(s, n);
    g_tracking = 0;

    int correct = 1;
    for (size_t i = 0; i < n; i++)
        if (s[i] != (char)('A' + (i % 26))) { correct = 0; break; }
    int no_alloc = (g_alloc_count == 0 && g_max_block == 0);
    printf("inplace n=%-8zu core=%-7s allocs=%ld maxblock=%zu correct=%s => %s\n",
           n, core, g_alloc_count, g_max_block, correct ? "yes" : "NO",
           (correct && no_alloc) ? "PASS" : "FAIL");
    free(s);
    return correct && no_alloc;
}

static int check_batch(size_t n) {
    /* 两段：n 与 n/3，走 ptr 批量入口 */
    size_t n2 = n / 3 + 1;
    char *a = (char *)malloc(n + 1);
    char *b = (char *)malloc(n2 + 1);
    for (size_t i = 0; i < n; i++) a[i] = (char)('a' + (i % 26));
    for (size_t i = 0; i < n2; i++) b[i] = (char)('m' + (i % 13));
    a[n] = b[n2] = 0;
    char *ptrs[2] = {a, b};
    size_t lens[2] = {n, n2};

    g_alloc_count = 0; g_total_bytes = 0; g_max_block = 0;
    g_tracking = 1;
    size_t total = p3_upper_batch((const char *const *)ptrs, lens, 2);
    g_tracking = 0;

    int correct = (total == n + n2);
    for (size_t i = 0; i < n && correct; i++)
        if (a[i] != (char)('A' + (i % 26))) correct = 0;
    for (size_t i = 0; i < n2 && correct; i++)
        if (b[i] != (char)('M' + (i % 13))) correct = 0;
    int no_alloc = (g_alloc_count == 0 && g_max_block == 0);
    printf("batch   n=%-8zu n2=%-6zu allocs=%ld maxblock=%zu correct=%s => %s\n",
           n, n2, g_alloc_count, g_max_block, correct ? "yes" : "NO",
           (correct && no_alloc) ? "PASS" : "FAIL");
    free(a); free(b);
    return correct && no_alloc;
}

int main(void) {
    setbuf(stdout, NULL);
    size_t sizes[] = {0, 1, 2, 3, 31, 32, 33, 63, 64, 65, 999, 1000, 1001,
                      1200, 1201, 24000, 100000, 1000000, 1000001};
    const char *cores[] = {"auto", "scalar", "avx2", "avx512"};
    int ok = 1;
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        for (size_t c = 0; c < sizeof cores / sizeof cores[0]; c++)
            ok &= check_inplace(sizes[i], cores[c]);
        ok &= check_batch(sizes[i]);
    }
    printf("\n%s\n", ok ? "ALL PASS" : "SOME FAILURE");
    return ok ? 0 : 1;
}
