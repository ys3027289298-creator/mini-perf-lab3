/*
 * splitfast.c —— 单字节分隔符高速切分实现。
 *
 * 设计要点见 include/splitfast.h。热路径是一趟流式字节扫描：x86_64 上
 * 用 AVX2 一次比较 32 字节、movemask 取分隔符位图后按 ctz 展开边界；
 * 不支持 AVX2 时走去掉串尾哨兵判断的紧凑标量循环。不做逐段 malloc、
 * 不调用 strlen（长度由参数给出）。
 */
#include "splitfast.h"

#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) && defined(__GNUC__)
#include <immintrin.h>
#define SF_X86_SIMD 1
#endif

/* ---------------- 统计账本 ---------------- */

static uint64_t g_sf_calls = 0;
static uint64_t g_sf_in_bytes = 0;
static uint64_t g_sf_result_bytes = 0;

void sf_stats_reset(void) {
    g_sf_calls = 0;
    g_sf_in_bytes = 0;
    g_sf_result_bytes = 0;
}

void sf_stats_get(uint64_t *calls, uint64_t *input_bytes, uint64_t *result_bytes) {
    if (calls) *calls = g_sf_calls;
    if (input_bytes) *input_bytes = g_sf_in_bytes;
    if (result_bytes) *result_bytes = g_sf_result_bytes;
}

static int sf_len_ok(size_t n) {
    return n <= (size_t)UINT32_MAX;
}

/* ---------------- 扫描内核：标量回退 ---------------- */

static size_t scan_ends_scalar(const unsigned char *s, size_t n,
                               unsigned char sep, uint32_t *ends, size_t cap) {
    size_t k = 0;
    for (size_t i = 0; i < n; ++i) {
        if (s[i] == sep) {
            if (k >= cap) return (size_t)-1;
            ends[k++] = (uint32_t)i; /* 分隔符位置即该段排他结束偏移 */
        }
    }
    if (k >= cap) return (size_t)-1;
    ends[k++] = (uint32_t)n; /* 最后一段收在串尾 */
    return k;
}

static size_t count_sep_scalar(const unsigned char *s, size_t n, unsigned char sep) {
    size_t c = 0;
    for (size_t i = 0; i < n; ++i) c += (s[i] == sep);
    return c;
}

/* ---------------- 扫描内核：AVX2 快路径（运行时分发） ---------------- */

#ifdef SF_X86_SIMD
__attribute__((target("avx2")))
static size_t scan_ends_avx2(const unsigned char *s, size_t n,
                            unsigned char sep, uint32_t *ends, size_t cap) {
    const __m256i vsep = _mm256_set1_epi8((char)sep);
    size_t k = 0, i = 0;

    for (; i + 32 <= n; i += 32) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)(s + i));
        unsigned mask = (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, vsep));
        while (mask) {
            unsigned bit = (unsigned)__builtin_ctz(mask);
            if (k >= cap) return (size_t)-1;
            ends[k++] = (uint32_t)(i + bit);
            mask &= mask - 1;
        }
    }
    for (; i < n; ++i) {
        if (s[i] == sep) {
            if (k >= cap) return (size_t)-1;
            ends[k++] = (uint32_t)i;
        }
    }
    if (k >= cap) return (size_t)-1;
    ends[k++] = (uint32_t)n;
    return k;
}

__attribute__((target("avx2")))
static size_t count_sep_avx2(const unsigned char *s, size_t n, unsigned char sep) {
    const __m256i vsep = _mm256_set1_epi8((char)sep);
    size_t c = 0, i = 0;
    for (; i + 32 <= n; i += 32) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)(s + i));
        unsigned mask = (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, vsep));
        c += (size_t)__builtin_popcount(mask);
    }
    for (; i < n; ++i) c += (s[i] == sep);
    return c;
}

static int sf_has_avx2(void) {
    __builtin_cpu_init();
    return __builtin_cpu_supports("avx2") != 0;
}
#else
static int sf_has_avx2(void) { return 0; }
#endif

const char *sf_impl_name(void) {
    return sf_has_avx2() ? "avx2" : "scalar";
}

/* ---------------- 公开基础入口 ---------------- */

size_t sf_count_segments(const char *s, size_t n, unsigned char sep) {
    if (s == NULL) return (size_t)-1;
    const unsigned char *u = (const unsigned char *)s;
    size_t nsep = sf_has_avx2() ? count_sep_avx2(u, n, sep)
                                : count_sep_scalar(u, n, sep);
    return nsep + 1;
}

size_t sf_scan_ends(const char *s, size_t n, unsigned char sep,
                    uint32_t *ends, size_t cap) {
    if (s == NULL || ends == NULL || !sf_len_ok(n)) return (size_t)-1;
    const unsigned char *u = (const unsigned char *)s;
    return sf_has_avx2() ? scan_ends_avx2(u, n, sep, ends, cap)
                         : scan_ends_scalar(u, n, sep, ends, cap);
}

/* ---------------- 单块 blob 产品路径 ---------------- */

int sf_cut_blob(const char *s, size_t n, unsigned char sep,
                void **out_blob, size_t *out_len) {
    if (s == NULL || out_blob == NULL || out_len == NULL || !sf_len_ok(n))
        return -1;

    /* 第一趟（SIMD 计数）：得到精确段数与表尺寸。 */
    const unsigned char *u = (const unsigned char *)s;
    size_t nsep = sf_has_avx2() ? count_sep_avx2(u, n, sep)
                                : count_sep_scalar(u, n, sep);
    size_t nseg = nsep + 1;
    size_t table_bytes = nseg * sizeof(uint32_t);
    size_t total = sizeof(sf_blob_hdr) + table_bytes + n;
    if (total < sizeof(sf_blob_hdr)) return -1; /* 溢出兜底 */

    unsigned char *b = (unsigned char *)malloc(total);
    if (!b) return -1;

    sf_blob_hdr *h = (sf_blob_hdr *)b;
    h->magic = SF_MAGIC;
    h->version = SF_VERSION;
    h->n = (uint32_t)n;
    h->nseg = (uint32_t)nseg;
    h->ends_count = (uint32_t)nseg;
    h->data_len = (uint32_t)n;

    uint32_t *ends = (uint32_t *)(b + sizeof(sf_blob_hdr));
    unsigned char *data = b + sizeof(sf_blob_hdr) + table_bytes;

    /* 整串副本一次 memcpy（优化过的 libc 拷贝），再在原串上建边界表；
     * 坐标对副本同样成立。 */
    if (n) memcpy(data, s, n);
    size_t got = sf_scan_ends(s, n, sep, ends, nseg);
    if (got != nseg) { free(b); return -1; }

    *out_blob = b;
    *out_len = total;

    ++g_sf_calls;
    g_sf_in_bytes += n;
    g_sf_result_bytes += total;
    return 0;
}

void sf_blob_free(void *blob) {
    free(blob);
}

/* ---------------- 边界索引产品路径 ---------------- */

int sf_index_alloc(const char *s, size_t n, unsigned char sep,
                   uint32_t **out_ends, size_t *out_n) {
    if (s == NULL || out_ends == NULL || out_n == NULL || !sf_len_ok(n))
        return -1;

    size_t nseg = sf_count_segments(s, n, sep);
    if (nseg == (size_t)-1) return -1;
    uint32_t *ends = (uint32_t *)malloc(nseg * sizeof(uint32_t));
    if (!ends) return -1;

    size_t got = sf_scan_ends(s, n, sep, ends, nseg);
    if (got == (size_t)-1 || got != nseg) {
        free(ends);
        return -1;
    }

    *out_ends = ends;
    *out_n = nseg;

    ++g_sf_calls;
    g_sf_in_bytes += n;
    g_sf_result_bytes += nseg * sizeof(uint32_t);
    return 0;
}

void sf_table_free(uint32_t *ends) {
    free(ends);
}

/* ---------------- 逐段独立所有权路径 ---------------- */

int sf_split_owned(const char *s, size_t n, unsigned char sep,
                   char ***out, size_t *out_n) {
    if (s == NULL || out == NULL || out_n == NULL || !sf_len_ok(n))
        return -1;

    size_t nseg = sf_count_segments(s, n, sep);
    if (nseg == (size_t)-1) return -1;
    char **parts = (char **)malloc(nseg * sizeof(char *));
    if (!parts) return -1;

    /* 与 sf_scan_ends 同语义的一趟切分，每段一块独立 NUL 结尾内存。 */
    size_t k = 0, start = 0;
    int ok = 1;
    for (size_t i = 0; i <= n && ok; ++i) {
        if (i == n || (unsigned char)s[i] == sep) {
            size_t len = i - start;
            char *p = (char *)malloc(len + 1);
            if (!p) { ok = 0; break; }
            memcpy(p, s + start, len);
            p[len] = '\0';
            parts[k++] = p;
            start = i + 1;
        }
    }

    if (!ok || k != nseg) {
        for (size_t i = 0; i < k; ++i) free(parts[i]);
        free(parts);
        return -1;
    }

    *out = parts;
    *out_n = nseg;
    return 0;
}

void sf_seg_free(char *seg) {
    free(seg);
}

void sf_segments_free(char **parts, size_t n) {
    if (!parts) return;
    for (size_t i = 0; i < n; ++i) free(parts[i]); /* free(NULL) 安全 */
    free(parts);
}
