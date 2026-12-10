/*
 * HTML 实体还原的堆开销 / 峰值内存验证（对应题面「峰值内存不超过输出
 * 的一倍二」与现状「一倍八」的优化目标）。
 *
 * 手法与仓库既有 alloc 测试相同：链接期拦截 malloc/calloc/realloc/free，
 * 在被测内核序列窗口内统计分配次数与字节数。被测序列是产品路径实际
 * 调用的内核序列：
 *   p3_unescape_html_len_n（求确切输出长度）
 *     + p3_unescape_html_n（写入调用方提供的、容量足够的输出缓冲）
 * 输出缓冲在统计窗口外分配，属于「输出本身」；窗口内内核不得有任何
 * 堆分配（SSE2 扫描/压缩发射只用寄存器与栈），故内核额外开销为 0。
 *
 * 同时按题面比例口径打印：调用方输出缓冲上界 n+1 与实际输出 out_len、
 * 以及窗口内申请总量 / out_len（恒为 0）。Python 产品入口的 tracemalloc
 * 1.2 倍闸口在 tests/test_unescape_py.py 与 bench/bench_unescape_accept.py。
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

static const char FILLER[] =
    "Frontend report line with ordinary words, numbers 12345, punctuation "
    "like commas and periods; payload text carried from the web client. ";

/* 构造长度恰好 n 的「前端上报转义串」：先定注入计划（五个实体循环），
 * 用展开增量反推原始填充长度，再做五实体编码，保证结果 len == n。 */
static char *make_reported(size_t n)
{
    static const char *ents[5] = { "&amp;", "&lt;", "&gt;", "&quot;", "&#39;" };
    size_t k = n / 200;
    if (k == 0 && n >= 12) k = 1;
    long expansion = 0;
    for (size_t j = 0; j < k; j++) expansion += (long)strlen(ents[j % 5]) - 1;
    size_t raw_len = n - (size_t)expansion;
    char *raw = malloc(raw_len + 1);
    if (!raw) return NULL;
    size_t fl = strlen(FILLER);
    for (size_t i = 0; i < raw_len; i++) raw[i] = FILLER[i % fl];
    raw[raw_len] = 0;
    static const char chars[5] = { '&', '<', '>', '"', '\'' };
    for (size_t j = 0; j < k; j++) {
        size_t pos = (100 + j * 173) % raw_len;
        raw[pos] = chars[j % 5];
    }
    char *s = malloc(n + 1);
    if (!s) { free(raw); return NULL; }
    size_t w = 0;
    for (size_t i = 0; i < raw_len; ) {
        unsigned char c = (unsigned char)raw[i];
        const char *e = NULL;
        for (int t = 0; t < 5; t++) if (c == (unsigned char)chars[t]) { e = ents[t]; break; }
        if (e) { size_t l = strlen(e); memcpy(s + w, e, l); w += l; i++; }
        else s[w++] = raw[i++];
    }
    s[w] = 0;
    free(raw);
    if (w != n) printf("  (fixture warn: n=%zu built=%zu)\n", n, w);
    return s;
}

static char *make_plain(size_t n)
{
    char *s = malloc(n + 1);
    if (!s) return NULL;
    memset(s, 'a', n);
    s[n] = 0;
    return s;
}

/* 检查一次内核序列；abi=1 时改走 NUL 结尾 ABI 入口（内部同样 len+n）。 */
static int check(const char *kind, size_t n, const char *s, int abi)
{
    size_t cap = n + 1;                 /* 还原只压缩：n+1 是充分上界 */
    char *out = malloc(cap);            /* 输出缓冲在统计窗口外分配 */
    if (!out) { printf("oom\n"); failures++; return 0; }

    g_alloc_count = 0; g_total_bytes = 0; g_max_block = 0;
    g_tracking = 1;
    size_t out_len;
    if (abi) {
        out_len = p3_unescape_html(s, out, cap);
    } else {
        size_t need = p3_unescape_html_len_n(s, n);
        out_len = p3_unescape_html_n(s, n, out, need + 1);
    }
    g_tracking = 0;

    double kernel_ratio = out_len ? (double)g_total_bytes / (double)out_len : 0.0;
    /* 题面内存口径：调用方为本次还原持有的缓冲上界 / 实际输出。
       产品扩展 ASCII 快路径只分配 out_len 大小的返回 str（见 py 测试），
       C ABI 这里给的是 n+1 上界缓冲；稀疏夹具下 n/out 接近 1。 */
    double buf_ratio = out_len ? (double)cap / (double)out_len : 0.0;
    int ok = (g_alloc_count == 0 && g_total_bytes == 0 && kernel_ratio <= 1.2);
    printf("  %-14s n=%-8zu out=%-8zu allocs=%-3ld total=%-5ld maxblk=%-6zu "
           "kernel_overhead=%.2f%% buf/out=%.3f => %s\n",
           kind, n, out_len, g_alloc_count, g_total_bytes, g_max_block,
           kernel_ratio * 100.0, buf_ratio, ok ? "PASS" : "FAIL");
    if (!ok) failures++;
    free(out);
    return ok;
}

int main(void)
{
    setbuf(stdout, NULL);
    /* 覆盖题面关键档位：2400（14us 锚点串）、3600→720000（放大线索）、1M（SLO） */
    size_t sizes[] = { 0, 1, 2, 9, 12, 2400, 2401, 3600, 100000, 720000, 1000000 };
    for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
        size_t n = sizes[i];
        size_t fn = n ? n : 1;
        char *rep = make_reported(fn);
        char *pl = make_plain(fn);
        if (rep) check("reported-core", n, rep, 0);
        if (pl)  check("plain-core", n, pl, 0);
        if (n == 2400 || n == 720000 || n == 1000000)
            if (rep) check("reported-abi", n, rep, 1);
        free(rep); free(pl);
    }
    if (failures) {
        printf("\nTEST_UNESCAPE_ALLOC FAILED: %d row(s)\n", failures);
        return 1;
    }
    printf("\nTEST_UNESCAPE_ALLOC ALL PASS (kernel window zero heap overhead)\n");
    return 0;
}
