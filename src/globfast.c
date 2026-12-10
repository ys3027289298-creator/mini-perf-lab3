/*
 * globfast.c —— 路由表通配匹配的段分解 / 锚定 / 贪心实现。
 * 设计与正确性论证见 include/globfast.h 顶部注释。
 */
#if !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L
#endif

#include "globfast.h"

#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#define P3_GF_MAX_SEG 128

/* 一个非星号段：t 指向模式内（或编译拷贝内）的段首，len 为段长。
 * first_lit 是段内第一个非 '?' 字节的偏移；若整段都是 '?' 则等于 len。 */
typedef struct {
    const char *t;
    size_t len;
    size_t first_lit;
    unsigned char lit;
    int has_q;
} gf_seg;

/* 防止基准循环里的重复调用被优化器合并/外提：公共热入口不内联。
 * 对跨 TU / ctypes 调用者而言这本就是真实的调用 ABI 成本。 */
#if defined(__GNUC__)
#define GF_NOINLINE __attribute__((noinline))
#else
#define GF_NOINLINE
#endif

static uint64_t gf_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* 解析模式为段表（单遍扫描，分类与切分同时完成）。返回段总数
 * （可能 > cap，此时调用方走贪心兜底）；只把前 cap 个段写入 segs。
 * lead/trail 表示模式首/尾是否为 '*'；连续星号在此合并。 */
static int gf_parse(const char *p, size_t m, gf_seg *segs, int cap,
                    int *lead, int *trail) {
    int k = 0;
    *lead = (m > 0 && p[0] == '*');
    *trail = (m > 0 && p[m - 1] == '*');
    size_t q = 0;
    while (q < m) {
        if (p[q] == '*') {
            q++;
            continue;
        }
        size_t st = q;
        gf_seg tmp;
        tmp.t = p + st;
        tmp.len = 0;
        tmp.has_q = 0;
        tmp.lit = 0;
        size_t first_lit = (size_t)-1;
        while (q < m && p[q] != '*') {
            unsigned char c = (unsigned char)p[q];
            if (c == '?') {
                tmp.has_q = 1;
            } else if (first_lit == (size_t)-1) {
                first_lit = q - st;
                tmp.lit = c;
            }
            q++;
        }
        tmp.len = q - st;
        tmp.first_lit = (first_lit == (size_t)-1) ? tmp.len : first_lit;
        if (k < cap) segs[k] = tmp;
        k++;
    }
    return k;
}

/* 段 g 是否在 s 的 pos 处匹配（调用方保证 pos+g->len <= n）。 */
static inline int gf_seg_at(const char *s, size_t pos, const gf_seg *g) {
    /* 整段都是 '?'：长度边界已由调用方保证，直接命中。 */
    if (g->first_lit == g->len) return 1;
    if (!g->has_q) {
        return memcmp(s + pos, g->t, g->len) == 0;
    }
    for (size_t k = 0; k < g->len; k++) {
        char c = g->t[k];
        if (c != '?' && c != s[pos + k]) return 0;
    }
    return 1;
}

/* 在 s[pos..hi) 内找段 g 的最早匹配起点；找不到返回 -1。
 * 用段内第一个字面字节做 memchr 候选筛选，再整段校验。 */
static long gf_seg_find(const char *s, size_t hi, size_t pos, const gf_seg *g) {
    if (g->len == 0) return (long)pos;
    if (pos + g->len > hi) return -1;
    if (g->first_lit == g->len) return (long)pos; /* 全 '?' 段：长度够即可 */

    size_t lo = g->first_lit;
    const unsigned char *base = (const unsigned char *)s + pos + lo;
    size_t rem = hi - (pos + lo);
    const unsigned char *end = (const unsigned char *)s + hi;
    while (rem > 0) {
        const unsigned char *hit = memchr(base, g->lit, rem);
        if (!hit) return -1;
        size_t litpos = (size_t)(hit - (const unsigned char *)s);
        size_t start = litpos - lo;
        if (start + g->len > hi) return -1;
        if (gf_seg_at(s, start, g)) return (long)start;
        base = hit + 1;
        rem = (size_t)(end - base);
    }
    return -1;
}

/* 正确的经典贪心双指针（星号优先判定，避免把文本里的字面 '*' 当字面量）。
 * 仅用于段数超过上限的超长模式兜底；语义同样等价于回溯。 */
static int gf_greedy_safe(const char *s, size_t n, const char *p, size_t m) {
    size_t i = 0, j = 0;
    size_t star = (size_t)-1, mark = 0;
    while (i < n) {
        if (j < m && p[j] == '*') {
            star = j++;
            mark = i;
        } else if (j < m && (p[j] == '?' || p[j] == s[i])) {
            i++;
            j++;
        } else if (star != (size_t)-1) {
            j = star + 1;
            i = ++mark;
        } else {
            return 0;
        }
    }
    while (j < m && p[j] == '*') j++;
    return j == m;
}

/* 段表上的核心匹配。 */
static int gf_run_parsed(const char *s, size_t n, const gf_seg *segs, int K,
                         int lead, int trail) {
    if (K == 0) return 1; /* 模式只有星号（空模式由调用方单独处理） */

    if (K == 1) {
        const gf_seg *g = &segs[0];
        if (g->len > n) return 0;
        if (!lead && !trail) return n == g->len && gf_seg_at(s, 0, g);
        if (!lead) return gf_seg_at(s, 0, g);
        if (!trail) return gf_seg_at(s, n - g->len, g);
        return gf_seg_find(s, n, 0, g) >= 0;
    }

    size_t cur = 0;
    int i0 = 0;

    /* 首段无前置星号：锚定串首。 */
    if (!lead) {
        const gf_seg *g = &segs[0];
        if (g->len > n || !gf_seg_at(s, 0, g)) return 0;
        cur = g->len;
        i0 = 1;
    }

    /* 末段无后置星号：锚定串尾；中间段必须落在 [cur, end)。 */
    if (!trail) {
        const gf_seg *last = &segs[K - 1];
        if (last->len > n) return 0;
        size_t end = n - last->len;
        if (!gf_seg_at(s, end, last)) return 0;
        for (int idx = i0; idx <= K - 2; idx++) {
            long at = gf_seg_find(s, end, cur, &segs[idx]);
            if (at < 0) return 0;
            cur = (size_t)at + segs[idx].len;
        }
        return cur <= end;
    }

    /* 结尾有星号：其余段按最早出现顺序放置。 */
    for (int idx = i0; idx < K; idx++) {
        long at = gf_seg_find(s, n, cur, &segs[idx]);
        if (at < 0) return 0;
        cur = (size_t)at + segs[idx].len;
    }
    return 1;
}

GF_NOINLINE int p3_gf_match_n(const char *s, size_t n, const char *pat, size_t m) {
    if (m == 0) return n == 0;
    /* 单遍切分 + 分类；0/1 个星的常见路由形态在 gf_run_parsed 里走
     * 定长比较 / 首尾锚定 memcmp（全 '?' 段 O(1)），无递归无回溯。 */
    gf_seg segs[P3_GF_MAX_SEG];
    int lead, trail;
    int K = gf_parse(pat, m, segs, P3_GF_MAX_SEG, &lead, &trail);
    if (K > P3_GF_MAX_SEG) return gf_greedy_safe(s, n, pat, m);
    return gf_run_parsed(s, n, segs, K, lead, trail);
}

GF_NOINLINE int p3_gf_match(const char *s, const char *pat) {
    return p3_gf_match_n(s, strlen(s), pat, strlen(pat));
}

/* ---- 编译模式（路由表一次性构建） ---- */
struct p3_gf {
    char *pat;
    size_t pat_len;
    gf_seg seg[P3_GF_MAX_SEG];
    int nseg;
    int lead;
    int trail;
    int greedy_fallback;
};

int p3_gf_compile(const char *pat, p3_gf **out) {
    if (!pat || !out) return -1;
    size_t m = strlen(pat);
    p3_gf *g = (p3_gf *)calloc(1, sizeof(*g));
    if (!g) return -1;
    g->pat = (char *)malloc(m + 1);
    if (!g->pat) { free(g); return -1; }
    memcpy(g->pat, pat, m + 1);
    g->pat_len = m;
    int K = gf_parse(g->pat, m, g->seg, P3_GF_MAX_SEG, &g->lead, &g->trail);
    g->nseg = K;
    g->greedy_fallback = (K > P3_GF_MAX_SEG);
    *out = g;
    return 0;
}

void p3_gf_free(p3_gf *g) {
    if (!g) return;
    free(g->pat);
    free(g);
}

GF_NOINLINE int p3_gf_match_c(const p3_gf *g, const char *s, size_t n) {
    if (!g || !s) return 0;
    if (g->greedy_fallback) return gf_greedy_safe(s, n, g->pat, g->pat_len);
    if (g->pat_len == 0) return n == 0;
    return gf_run_parsed(s, n, g->seg, g->nseg, g->lead, g->trail);
}

size_t p3_gf_route_first(p3_gf *const *routes, size_t nroutes,
                         const char *s, size_t n) {
    if (!routes || !s || nroutes == 0) return (size_t)-1;
    for (size_t i = 0; i < nroutes; i++) {
        if (routes[i] && p3_gf_match_c(routes[i], s, n)) return i;
    }
    return (size_t)-1;
}

/* ---- 批量基准 ---- */
static volatile unsigned gf_bench_sink;

double p3_gf_bench_pairs(const char *const *ss, const size_t *ns,
                        const char *const *ps, const size_t *ms,
                        size_t npairs, size_t repeats) {
    if (!ss || !ns || !ps || !ms || npairs == 0 || repeats == 0) return 0.0;
    unsigned acc = 0;
    uint64_t t0 = gf_now_ns();
    for (size_t r = 0; r < repeats; r++) {
        for (size_t i = 0; i < npairs; i++) {
            acc ^= (unsigned)p3_gf_match_n(ss[i], ns[i], ps[i], ms[i]);
        }
    }
    uint64_t dt = gf_now_ns() - t0;
    gf_bench_sink = acc;
    return (double)dt / ((double)npairs * (double)repeats);
}

double p3_gf_bench_oneshot(const char *s, const char *pat, size_t calls) {
    if (!s || !pat || calls == 0) return 0.0;
    const char *ss[1] = { s };
    const size_t ns[1] = { strlen(s) };
    const char *ps[1] = { pat };
    const size_t ms[1] = { strlen(pat) };
    return p3_gf_bench_pairs(ss, ns, ps, ms, 1, calls);
}

double p3_gf_bench_compiled(const p3_gf *g, const char *s, size_t n, size_t calls) {
    if (!g || !s || calls == 0) return 0.0;
    unsigned acc = 0;
    uint64_t t0 = gf_now_ns();
    for (size_t i = 0; i < calls; i++) acc ^= (unsigned)p3_gf_match_c(g, s, n);
    uint64_t dt = gf_now_ns() - t0;
    gf_bench_sink = acc;
    return (double)dt / (double)calls;
}

const char *p3_gf_version(void) {
    return "globfast 1.0 (segment-anchor greedy, C11)";
}
