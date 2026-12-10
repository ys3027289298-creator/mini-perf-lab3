/*
 * p3_strrev 堆分配验证（需求第 5、6 条）。
 *
 * 通过链接期拦截 malloc/calloc/realloc/free，统计一次 p3_strrev 调用
 * 期间在 C 堆上发生的：
 *   - 分配次数
 *   - 累计申请字节数、单次最大块
 *
 * 合格标准：
 *   分配次数 == 0                      （反转本身零堆申请，更不会有 n 块）
 *   最大块   == 0 字节                 （不存在与串等长的临时块）
 * 从而「反转期间不申请与串等长的临时块」「堆占用 <= 串长一成」自然成立
 * （算法临时堆占用为 0，仅用寄存器/栈上一个 char 做交换）。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include "perf3.h"

/* ---- 轻量分配拦截 ---- */
static long g_alloc_count = 0;     /* 反转窗口内的分配次数 */
static long g_total_bytes = 0;     /* 反转窗口内累计字节 */
static size_t g_max_block = 0;     /* 反转窗口内最大单块 */
static int g_tracking = 0;         /* 仅在调用 p3_strrev 期间计数 */

/* 真实分配器符号（glibc 提供 __libc_* 兜底，避免 dlsym(RTLD_NEXT) 自循环） */
extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void __libc_free(void *);

void *malloc(size_t n) {
    if (g_tracking) { g_alloc_count++; g_total_bytes += (long)n; if (n > g_max_block) g_max_block = n; }
    return __libc_malloc(n);
}
void *calloc(size_t a, size_t b) {
    if (g_tracking) { size_t n = a * b; g_alloc_count++; g_total_bytes += (long)n; if (n > g_max_block) g_max_block = n; }
    return __libc_calloc(a, b);
}
void *realloc(void *p, size_t n) {
    if (g_tracking) { g_alloc_count++; g_total_bytes += (long)n; if (n > g_max_block) g_max_block = n; }
    return __libc_realloc(p, n);
}
void free(void *p) { __libc_free(p); }

static int check_length(size_t n) {
    char *s = (char *)malloc(n + 1);          /* 工作缓冲，不计入反转窗口 */
    for (size_t i = 0; i < n; i++) s[i] = (char)('a' + (i % 26));
    s[n] = 0;
    char *expect = (char *)malloc(n + 1);
    for (size_t i = 0; i < n; i++) expect[i] = s[n - 1 - i];
    expect[n] = 0;

    g_alloc_count = 0; g_total_bytes = 0; g_max_block = 0;
    g_tracking = 1;
    p3_strrev(s);                            /* 被测窗口 */
    g_tracking = 0;

    int correct = (memcmp(s, expect, n + 1) == 0);
    int no_alloc = (g_alloc_count == 0 && g_max_block == 0);
    int within_10pct = ((size_t)g_total_bytes <= n / 10);  /* 0 必然满足 */

    printf("n=%-8zu parity=%-3s allocs=%-3ld maxblock=%-6zu total=%-6ld "
           "correct=%s no_tmp_block=%s heap<=10%%=%s => %s\n",
           n, (n % 2 ? "odd" : "even"), g_alloc_count, g_max_block,
           g_total_bytes,
           correct ? "yes" : "NO", no_alloc ? "yes" : "NO",
           within_10pct ? "yes" : "NO",
           (correct && no_alloc && within_10pct) ? "PASS" : "FAIL");

    free(expect);
    free(s);
    return correct && no_alloc && within_10pct;
}

int main(void) {
    setbuf(stdout, NULL);
    size_t sizes[] = {0, 1, 2, 3, 4, 5, 7, 8, 999, 1000, 1001, 2000, 2001,
                      20000, 20001, 100000, 1000000, 1000001};
    int ok = 1;
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
        ok &= check_length(sizes[i]);
    printf("\n%s\n", ok ? "ALL PASS" : "SOME FAILURE");
    return ok ? 0 : 1;
}
