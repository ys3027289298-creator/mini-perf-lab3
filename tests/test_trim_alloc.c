/* p3_trim 堆分配验证：链接期拦截 malloc/calloc/realloc，
 * 断言一次去空白窗口内零分配、最大块为 0、累计字节为 0。
 * 三条一起满足，自然覆盖「堆占用不超过串长一成」。 */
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
    if (g_tracking) { size_t n = a * b; g_alloc_count++; g_total_bytes += (long)n; if (n > g_max_block) g_max_block = n; }
    return __libc_calloc(a, b);
}
void *realloc(void *p, size_t n) {
    if (g_tracking) { g_alloc_count++; g_total_bytes += (long)n; if (n > g_max_block) g_max_block = n; }
    return __libc_realloc(p, n);
}
void free(void *p) { __libc_free(p); }

static int check(size_t n, size_t pad_l, size_t pad_r) {
    if (pad_l + pad_r > n) return 1;              /* 跳过放不下的档 */
    char *s = (char *)malloc(n + 1);
    if (!s) return 0;
    size_t body = n - pad_l - pad_r;
    memset(s, 'x', n);
    if (pad_l) memset(s, ' ', pad_l);
    if (pad_r) memset(s + n - pad_r, ' ', pad_r);
    s[n] = 0;

    char *expect = (char *)malloc(body + 1);
    if (!expect) { free(s); return 0; }
    memcpy(expect, s + pad_l, body);
    expect[body] = 0;

    p3_trim_span_t sp = p3_trim_span(s);

    g_alloc_count = 0; g_total_bytes = 0; g_max_block = 0;
    g_tracking = 1;
    p3_trim(s);                                  /* 被测窗口 */
    g_tracking = 0;

    int correct = (strcmp(s, expect) == 0);
    /* 全空白时两端向中间收敛，合法结果是空区间（起点可落在 n）；否则精确对上 */
    int span_ok = body ? (sp.start == pad_l && sp.end == n - pad_r)
                       : (sp.start == sp.end);
    int no_alloc = (g_alloc_count == 0 && g_max_block == 0 && g_total_bytes == 0);
    int heap_ok = ((size_t)g_total_bytes <= n / 10);   /* 0 必然满足 */

    int ok = correct && span_ok && no_alloc && heap_ok;
    if (!ok || n <= 1000) {
        printf("n=%-8zu pad=%-6zu allocs=%-2ld maxblock=%-4zu total=%-4ld "
               "correct=%s span=%s no_alloc=%s heap<=10%%=%s => %s\n",
               n, pad_l + pad_r, g_alloc_count, g_max_block, g_total_bytes,
               correct ? "yes" : "NO", span_ok ? "yes" : "NO",
               no_alloc ? "yes" : "NO", heap_ok ? "yes" : "NO",
               ok ? "PASS" : "FAIL");
    }
    free(expect);
    free(s);
    return ok;
}

int main(void) {
    setbuf(stdout, NULL);
    size_t sizes[] = {0, 1, 2, 3, 7, 16, 999, 1000, 1001, 2000, 2001,
                      20000, 20001, 100000, 1000001};
    int ok = 1;
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        size_t n = sizes[i];
        ok &= check(n, 0, 0);
        ok &= check(n, n / 2, n - n / 2);        /* 全空白 */
        if (n >= 3) {
            ok &= check(n, 1, 1);                /* 两端各一 */
            ok &= check(n, n / 4, n / 4);        /* 两端成片 */
        }
    }
    printf("\n%s\n", ok ? "ALL PASS" : "SOME FAILURE");
    return ok ? 0 : 1;
}
