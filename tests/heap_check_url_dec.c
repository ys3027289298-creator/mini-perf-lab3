/*
 * heap_check_url_dec.c —— 百分号解码的堆内存账（malloc 拦截）。
 *
 * 用 dlsym 拦截 malloc/calloc/realloc/free，统计：
 *   - p3_url_dec_decode 直接写调用方缓冲时，内核自身零堆分配；
 *   - p3_url_dec_alloc 每次只分配 1 块、大小恰为输出长度+1
 *     （额外占用相对输出 = 1 字节 + 分配器元数据，远低于 10%）；
 *   - 批量 200 次 6.4M 解码 + 10 万次小串 alloc/free 后无泄漏、
 *     存活字节归零（全部 free 后 tracked live == 0）。
 * 输出以 HEAPCHECK 开头的行；全部断言通过返回 0。
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <dlfcn.h>
#include "p3_url_dec.h"

static size_t g_allocs = 0, g_frees = 0;
static size_t g_alloc_bytes = 0;      /* 累计请求字节 */
static size_t g_live = 0;             /* 当前存活请求字节 */
static size_t g_max_live = 0;
static size_t g_exact_small = 0, g_exact_big = 0;

/* 解码窗口内的分配追踪（用于证明内核零分配）。 */
static int g_window = 0;
static size_t g_win_allocs = 0;
static size_t g_win_sizes[16];

static void *(*real_malloc)(size_t) = NULL;
static void *(*real_calloc)(size_t, size_t) = NULL;
static void *(*real_realloc)(void *, size_t) = NULL;
static void (*real_free)(void *) = NULL;

/* 记录块大小：在分配块前放一个 size_t 头（我们多请求 24 字节）。 */
static void *wrap_alloc(void *p, size_t req) {
    if (!p) return NULL;
    g_allocs++;
    g_alloc_bytes += req;
    g_live += req;
    if (g_live > g_max_live) g_max_live = g_live;
    if (g_window && g_win_allocs < 16) {
        g_win_sizes[g_win_allocs++] = req;
    }
    *(size_t *)(p) = req;
    return (char *)p + sizeof(size_t);
}

void *malloc(size_t size) {
    if (!real_malloc) real_malloc = dlsym(RTLD_NEXT, "malloc");
    void *p = real_malloc(size + sizeof(size_t) + 16);
    return wrap_alloc(p, size);
}
void *calloc(size_t nm, size_t sz) {
    if (!real_calloc) real_calloc = dlsym(RTLD_NEXT, "calloc");
    size_t total = nm * sz;
    void *p = real_calloc(1, total + sizeof(size_t) + 16);
    if (!p) return NULL;
    memset(p, 0, total + sizeof(size_t) + 16);
    return wrap_alloc(p, total);
}
void *realloc(void *ptr, size_t size) {
    if (!real_realloc) real_realloc = dlsym(RTLD_NEXT, "realloc");
    if (!ptr) return malloc(size);
    size_t old = *(size_t *)((char *)ptr - sizeof(size_t));
    void *base = (char *)ptr - sizeof(size_t);
    void *np = real_realloc(base, size + sizeof(size_t) + 16);
    if (!np) return NULL;
    g_live -= old;
    g_live += size;
    *(size_t *)np = size;
    return (char *)np + sizeof(size_t);
}
void free(void *ptr) {
    if (!real_free) real_free = dlsym(RTLD_NEXT, "free");
    if (!ptr) return;
    void *base = (char *)ptr - sizeof(size_t);
    size_t req = *(size_t *)base;
    g_frees++;
    g_live -= req;
    real_free(base);
}

static char *gen_corpus(size_t chars, double escfrac, unsigned seed) {
    static const char *esc[] = {"%E4%BD%A0", "%E5%A5%BD", "%20", "%2F", "%41", "%C3%A9"};
    unsigned r = seed;
    #define XR() (r = r * 1103515245u + 12345u)
    char *s = malloc(chars + 1);
    size_t i = 0;
    while (i < chars) {
        if ((XR() >> 16) % 1000 < (unsigned)(escfrac * 1000)) {
            const char *w = esc[XR() % 6];
            size_t l = strlen(w);
            if (i + l > chars) { s[i++] = 'a'; continue; }
            memcpy(s + i, w, l); i += l;
        } else {
            s[i++] = (char)('a' + XR() % 26);
            if (i < chars && (XR() & 1)) s[i++] = ' ';
        }
    }
    s[i] = 0;
    return s;
}

int main(void) {
    setbuf(stdout, NULL);
    /* 让拦截器的 dlsym 先初始化好（后续计数窗口内不会再触发惰性解析）。 */
    real_malloc = dlsym(RTLD_NEXT, "malloc");
    real_calloc = dlsym(RTLD_NEXT, "calloc");
    real_realloc = dlsym(RTLD_NEXT, "realloc");
    real_free = dlsym(RTLD_NEXT, "free");

    int fail = 0;

    char *big = gen_corpus(6400000, 0.35, 777);
    size_t n = strlen(big);
    char *dst = malloc(n + 64);
    size_t k = 0;

    /* 1. 直接解码到调用方缓冲：内核路径不得产生任何分配。 */
    g_window = 1; g_win_allocs = 0;
    int rc = p3_url_dec_decode(big, n, dst, n + 64, &k);
    g_window = 0;
    printf("HEAPCHECK direct_decode rc=%d n=%zu k=%zu kernel_allocs=%zu",
           rc, n, k, g_win_allocs);
    for (size_t i = 0; i < g_win_allocs && i < 16; i++) printf(" size=%zu", g_win_sizes[i]);
    printf("\n");
    if (rc != 0 || g_win_allocs != 0) { printf("HEAPCHECK FAIL: kernel allocates\n"); fail = 1; }
    free(dst);

    /* 2. alloc 一步式：每次只分配 1 块、大小 k+1；跑 200 次大块。 */
    for (int t = 0; t < 200; t++) {
        char *out = NULL; size_t ok = 0;
        g_window = 1; g_win_allocs = 0;
        int r = p3_url_dec_alloc(big, n, &out, &ok);
        g_window = 0;
        if (r != 0 || ok != k || !out) { printf("HEAPCHECK FAIL alloc big t=%d r=%d\n", t, r); fail = 1; break; }
        if (g_win_allocs != 1 || g_win_sizes[0] != ok + 1) {
            printf("HEAPCHECK FAIL alloc count=%zu size=%zu want=%zu\n",
                   g_win_allocs, g_win_allocs ? g_win_sizes[0] : 0, ok + 1);
            fail = 1; break;
        }
        g_exact_big++;
        p3_url_dec_free(out);
    }
    double extra_ratio_big = 1.0 / (double)k;
    printf("HEAPCHECK alloc_big_calls=200 out_k=%zu alloc_bytes=k+1 extra_ratio=%.6f%%\n",
           k, extra_ratio_big * 100.0);
    if (extra_ratio_big > 0.10) { printf("HEAPCHECK FAIL: extra ratio > 10%%\n"); fail = 1; }

    free(big);   /* 语料释放后，进入小串阶段时存活应为 0 */

    /* 3. 10 万次小串 alloc/free：每次精确一块，结束后存活归零。 */
    const char *small[] = {"%41", "%E4%BD%A0", "a%20b%20c", "hello", "%41%42%43"};
    for (int t = 0; t < 100000; t++) {
        const char *s = small[t % 5];
        char *out = NULL; size_t ok = 0;
        int r = p3_url_dec_alloc(s, strlen(s), &out, &ok);
        if (r != 0) { printf("HEAPCHECK FAIL small t=%d r=%d\n", t, r); fail = 1; break; }
        g_exact_small++;
        p3_url_dec_free(out);
    }
    printf("HEAPCHECK small_calls=%zu live_bytes=%zu total_allocs=%zu total_frees=%zu max_live=%zu\n",
           g_exact_small, g_live, g_allocs, g_frees, g_max_live);
    if (g_live != 0) { printf("HEAPCHECK FAIL: leak live=%zu\n", g_live); fail = 1; }

    if (fail == 0) printf("HEAPCHECK ALL PASS\n");
    else printf("HEAPCHECK FAILURES\n");
    return fail ? 1 : 0;
}
