/*
 * perf4 内存探针：精确统计 p4_reverse_words 内部的堆分配峰值。
 *
 * 做法：在包含 src/perf4.c 之前把它用到的 malloc/free 宏替换为带计数的
 * 包装器（底层走 glibc 的 __libc_malloc/__libc_free，避免 LD_PRELOAD 递归）；
 * 驱动 main 在 #undef 之后，自己的夹具分配仍用标准 malloc。
 *
 * 输出每行一个 `MEMJSON {...}`，供 bench/bench_rev.py 汇总。
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdatomic.h>

extern void *__libc_malloc(size_t);
extern void __libc_free(void *);

static _Atomic size_t g_live = 0;
static _Atomic size_t g_peak = 0;

/* 块头：在返回指针前存请求大小，free 时据此记账。 */
static void *mp_malloc(size_t n) {
    size_t need = n + sizeof(size_t);
    char *blk = (char *)__libc_malloc(need);
    if (!blk) return NULL;
    *(size_t *)blk = n;
    size_t live = atomic_fetch_add_explicit(&g_live, n, memory_order_relaxed) + n;
    size_t peak = atomic_load_explicit(&g_peak, memory_order_relaxed);
    while (live > peak) {
        if (atomic_compare_exchange_weak_explicit(&g_peak, &peak, live,
                                                 memory_order_relaxed,
                                                 memory_order_relaxed))
            break;
    }
    return blk + sizeof(size_t);
}

static void mp_free(void *p) {
    if (!p) return;
    char *blk = (char *)p - sizeof(size_t);
    size_t n = *(size_t *)blk;
    atomic_fetch_sub_explicit(&g_live, n, memory_order_relaxed);
    __libc_free(blk);
}

#define malloc(n) mp_malloc((size_t)(n))
#define free(p) mp_free((void *)(p))

#include "../src/perf4.c"

#undef malloc
#undef free

static void run_one(size_t n) {
    char *in = malloc(n + 1);
    char *out = malloc(n + 1);
    /* 确定性内容：每 7 字节一个空格，其余字母；首尾加空白。 */
    for (size_t i = 0; i < n; i++)
        in[i] = (i % 7 == 0) ? ' ' : (char)('a' + (i * 13) % 26);
    in[0] = ' ';
    in[n - 1] = '\n';
    in[n] = '\0';

    /* 预热（分配器/路径稳定），随后清零计数测正式一次。 */
    size_t r0 = p4_reverse_words(in, n, out, n + 1);
    (void)r0;
    atomic_store_explicit(&g_live, 0, memory_order_relaxed);
    atomic_store_explicit(&g_peak, 0, memory_order_relaxed);

    size_t r = p4_reverse_words(in, n, out, n + 1);
    size_t peak = atomic_load_explicit(&g_peak, memory_order_relaxed);
    size_t bm = p4_bitmap_bytes(n);

    printf("MEMJSON {\"n\":%zu,\"result_len\":%zu,\"bitmap_bytes_formula\":%zu,"
           "\"kernel_heap_peak\":%zu,\"kernel_heap_ratio\":%.5f,"
           "\"out_buffer_bytes\":%zu,\"out_plus_bitmap_ratio\":%.4f}\n",
           n, r, bm, peak, (double)peak / (double)n, n + 1,
           (double)(n + 1 + peak) / (double)n);

    free(in);
    free(out);
}

int main(void) {
    setbuf(stdout, NULL);
    printf("MEMTIER %s\n", p4_impl_tier());
    run_one(2000);        /* 栈位图路径：内核堆峰值应为 0 */
    run_one(1000000);     /* 堆位图路径：峰值应为 n/8 */
    run_one(10000000);    /* 10MB */
    return 0;
}
