/*
 * split_limit.c —— 限段切分的高性能边界索引内核。
 *
 * 与 src/perf3.c 里故意写慢的 p3_split / p3_split_n（每段一次 malloc、
 * 每次重新 strlen、Python 侧再逐段 ctypes 取值 + decode）相对：
 *
 *   1. 一趟线性扫描，直接产出每段的排他结束偏移表；内核零堆分配；
 *   2. 达到段数上限后立即收尾：第 M 段是已知结束于 n 的尾部，不必再扫
 *      剩余报文（生产路径上 cap=4 时只看前几个字段）；
 *   3. x86-64 上有 AVX2 运行时分发：32 字节一块用 movemask 找分隔符，
 *      标量尾部兜底；无 AVX2 时走等价标量实现，两条路径输出完全一致；
 *   4. 语义严格等于 s.split(sep, max_segments-1)，空段与首尾分隔符保留。
 */
#include "split_limit.h"

#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define SL_X86 1
#else
#define SL_X86 0
#endif

#if defined(__GNUC__)
#  define SL_LIKELY(x)   __builtin_expect(!!(x), 1)
#  define SL_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#  define SL_LIKELY(x)   (x)
#  define SL_UNLIKELY(x) (x)
#endif

/* 验收用调用账本：只统计公开入口的有效调用（热路径每次多两条自增，代价可忽略）。 */
static uint64_t g_sl_calls = 0;
static uint64_t g_sl_input_bytes = 0;

void p3_split_limit_stats_reset(void) {
    g_sl_calls = 0;
    g_sl_input_bytes = 0;
}

void p3_split_limit_stats(uint64_t *calls, uint64_t *input_bytes) {
    if (calls) *calls = g_sl_calls;
    if (input_bytes) *input_bytes = g_sl_input_bytes;
}

/* --------------------------------------------------------------------------
 * 标量内核。
 *
 * 表约定：ends[c] 记录第 c 个切点分隔符的位置（= 第 c 段的排他结束），
 * c 从 0 开始；最多记录 cuts_needed = max_segments - 1 个切点。
 * 扫描结束（或提前凑齐切点）后，末段结束于 n，写入 ends[segments-1]。
 * -------------------------------------------------------------------------- */
size_t p3_split_limited_ends_scalar(const char *s, size_t n, unsigned char sep,
                                   size_t max_segments, uint32_t *ends, size_t cap) {
    if (SL_UNLIKELY(!s || !ends || max_segments == 0 || cap == 0)) return 0;
    if (SL_UNLIKELY(n > UINT32_MAX)) return 0;
    if (SL_UNLIKELY(max_segments > cap)) return 0;

    const unsigned char *p = (const unsigned char *)s;
    const size_t cuts_needed = max_segments - 1;

    /* 只要一段：整串即唯一一段，无需扫描。 */
    if (cuts_needed == 0) {
        ends[0] = (uint32_t)n;
        return 1;
    }

    size_t cuts = 0; /* 已记录的切点数（= 已结束的段数） */
    for (size_t i = 0; i < n; ++i) {
        if (p[i] == sep) {
            ends[cuts] = (uint32_t)i;
            cuts++;
            if (cuts == cuts_needed) {
                /* 前 M-1 个切点已就位，最后一段吞掉剩余全部，结束于 n。 */
                ends[cuts] = (uint32_t)n;
                return cuts + 1;
            }
        }
    }

    /* 全串分隔符不足 M-1 个：自然段数 = cuts + 1。 */
    ends[cuts] = (uint32_t)n;
    return cuts + 1;
}

#if SL_X86
/* --------------------------------------------------------------------------
 * AVX2 内核：每 32 字节求分隔符掩码，按位序把分隔符位置写入偏移表。
 * 只对前 cuts_needed 个分隔符记账；凑齐即提前返回（与标量路径同构）。
 * -------------------------------------------------------------------------- */
__attribute__((target("avx2")))
static size_t sl_ends_avx2(const unsigned char *p, size_t n, unsigned char sep,
                           size_t max_segments, uint32_t *ends) {
    const size_t cuts_needed = max_segments - 1;
    if (cuts_needed == 0) {
        ends[0] = (uint32_t)n;
        return 1;
    }

    const __m256i vsep = _mm256_set1_epi8((char)sep);
    size_t cuts = 0;
    size_t i = 0;

    for (; i + 32 <= n; i += 32) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(p + i));
        unsigned mask = (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, vsep));
        while (mask) {
            unsigned j = (unsigned)__builtin_ctz(mask);
            mask &= mask - 1u;
            ends[cuts] = (uint32_t)(i + j);
            cuts++;
            if (cuts == cuts_needed) {
                ends[cuts] = (uint32_t)n;
                return cuts + 1;
            }
        }
    }

    /* 不足 32 字节的尾部走标量。 */
    for (; i < n; ++i) {
        if (p[i] == sep) {
            ends[cuts] = (uint32_t)i;
            cuts++;
            if (cuts == cuts_needed) {
                ends[cuts] = (uint32_t)n;
                return cuts + 1;
            }
        }
    }

    ends[cuts] = (uint32_t)n;
    return cuts + 1;
}

static int sl_avx2_available(void) {
    static int state = 0; /* 0=未探测 1=支持 -1=不支持 */
    if (state == 0) {
        __builtin_cpu_init();
        state = __builtin_cpu_supports("avx2") ? 1 : -1;
    }
    return state;
}
#endif /* SL_X86 */

size_t p3_split_limited_ends(const char *s, size_t n, unsigned char sep,
                             size_t max_segments, uint32_t *ends, size_t cap) {
    if (SL_UNLIKELY(!s || !ends || max_segments == 0 || cap == 0)) return 0;
    if (SL_UNLIKELY(n > UINT32_MAX)) return 0;
    if (SL_UNLIKELY(max_segments > cap)) return 0;
    g_sl_calls++;
    g_sl_input_bytes += (uint64_t)n;
#if SL_X86
    if (sl_avx2_available() > 0)
        return sl_ends_avx2((const unsigned char *)s, n, sep, max_segments, ends);
#endif
    return p3_split_limited_ends_scalar(s, n, sep, max_segments, ends, cap);
}

/* --------------------------------------------------------------------------
 * 旧风格所有权路径（仅对照 / 内存测试用）：与 src/perf3.c 的 p3_split_n
 * 同构——每个段独立 malloc + memcpy + NUL。封顶语义相同。
 * -------------------------------------------------------------------------- */
char **p3_split_segmented_ref(const char *s, size_t n, unsigned char sep,
                              size_t max_segments, size_t cap, size_t *out_n) {
    if (!s || max_segments == 0) {
        if (out_n) *out_n = 0;
        return NULL;
    }
    char **out = (char **)malloc((cap ? cap : max_segments) * sizeof(char *));
    if (!out) {
        if (out_n) *out_n = 0;
        return NULL;
    }
    size_t k = 0, start = 0;
    for (size_t i = 0; i <= n; ++i) {
        int cut = (i == n) ||
                  (((const unsigned char *)s)[i] == sep && k + 1 < max_segments);
        if (cut) {
            if (k >= cap) break;
            size_t len = i - start;
            char *part = (char *)malloc(len + 1);
            if (!part) break;
            if (len) memcpy(part, s + start, len);
            part[len] = '\0';
            out[k++] = part;
            start = i + 1;
        }
    }
    if (out_n) *out_n = k;
    return out;
}

void p3_split_segmented_ref_free(char **parts, size_t n) {
    if (!parts) return;
    for (size_t i = 0; i < n; ++i) free(parts[i]);
    free(parts);
}
