/*
 * HTML 转义的堆开销验证（对应验收条「额外开销不超过输出的两成」）。
 *
 * 与 tests/test_rev_alloc.c 同样的链接期拦截手法：在被测窗口内统计
 * malloc/calloc/realloc 的次数与字节数。被测序列是产品路径实际调用的
 * 内核序列：p3_escape_html_len_n（确切长度）+ p3_escape_html_n
 * （写入调用方提供的、容量足够的输出缓冲）。
 *
 * 合格标准：
 *   - 内核窗口内分配次数 == 0（SSE2 扫描与发射只用寄存器/栈）；
 *   - 窗口内申请字节 total == 0，故「额外开销 / 输出长度」= 0%，
 *     远低于 20% 上限；输出缓冲由调用方持有，不计入内核开销。
 * 另对 ABI 入口 p3_escape_html（cap 足够时内部同样是 len+n 两遍）
 * 做一次窗口验证。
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

static int failures = 0;

static char *make_sparse(size_t n) {
    const char *filler =
        "Rendered server template line with ordinary words, numbers 12345, "
        "and punctuation like commas, periods; filler text for the render path. ";
    size_t fl = strlen(filler);
    char *s = malloc(n + 1);
    for (size_t i = 0; i < n; i++) s[i] = filler[i % fl];
    static const char sp[] = { '&', '<', '>', '"' };
    for (size_t k = 0; k < n / 200; k++)
        s[(100 + k * 173) % n] = sp[k % 4];
    s[n] = 0;
    return s;
}

static char *make_plain(size_t n) {
    char *s = malloc(n + 1);
    memset(s, 'a', n);
    s[n] = 0;
    return s;
}

/* 检查一次内核序列；abi=1 时改走 NUL 结尾 ABI 入口。 */
static int check(const char *kind, size_t n, const char *s, int abi) {
    size_t cap = n * 6 + 1;
    char *out = malloc(cap);                 /* 输出缓冲在窗口外分配 */

    g_alloc_count = 0; g_total_bytes = 0; g_max_block = 0;
    g_tracking = 1;
    size_t out_len;
    if (abi) {
        out_len = p3_escape_html(s, out, cap);
    } else {
        size_t need = p3_escape_html_len_n(s, n);
        out_len = p3_escape_html_n(s, n, out, need + 1 < cap ? need + 1 : cap);
    }
    g_tracking = 0;

    double ratio = out_len ? (double)g_total_bytes / (double)out_len : 0.0;
    int ok = (g_alloc_count == 0 && g_total_bytes == 0 && ratio <= 0.20);
    printf("  %-14s n=%-8zu out=%-8zu allocs=%-3ld total=%-5ld maxblk=%-6zu "
           "overhead=%.2f%% <=20%% => %s\n",
           kind, n, out_len, g_alloc_count, g_total_bytes, g_max_block,
           ratio * 100.0, ok ? "PASS" : "FAIL");
    if (!ok) failures++;
    free(out);
    return ok;
}

int main(void) {
    setbuf(stdout, NULL);
    size_t sizes[] = { 0, 1, 2, 9, 2400, 2401, 100000, 1000000 };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        size_t n = sizes[i];
        char *sp = make_sparse(n ? n : 1);
        char *pl = make_plain(n ? n : 1);
        check("sparse-core", n, sp, 0);
        check("plain-core", n, pl, 0);
        if (n == 2400 || n == 1000000)
            check("sparse-abi", n, sp, 1);
        free(sp); free(pl);
    }
    if (failures) {
        printf("\nTEST_ESCAPE_ALLOC FAILED: %d row(s)\n", failures);
        return 1;
    }
    printf("\nTEST_ESCAPE_ALLOC ALL PASS (kernel window zero heap overhead)\n");
    return 0;
}
