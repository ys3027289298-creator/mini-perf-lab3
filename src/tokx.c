/*
 * tokx.c —— 多分隔符集合高速切分（perf-lab3 检索链路优化版）。
 *
 * 旧 p3_tokenize（src/perf3.c）对每个字符都在内层循环里遍历整个分隔符
 * 集合做比较，代价 O(n*nd)：分隔符 2->8 时扫描量翻 4 倍；且每个词一次
 * malloc。本文件：
 *   1. 256 项位图 / SIMD 逐块比较，成员判定与集合大小解耦（nd<=16 走
 *      向量；更大的集合走位图标量，仍是 O(n)）；
 *   2. 一趟扫描产出词边界：连续分隔符只产生一次“词结束”事件，天然无空词；
 *   3. 热路径无逐词分配：tkx_index 只写调用方的起点数组（零堆分配），
 *      tkx_pack 写调用方缓冲，tkx_cut_blob 只有一次整块 malloc；
 *   4. x86-64 上运行时分发 AVX-512VBMI2 / AVX2 / 标量，三条路径输出
 *      逐字节一致（tests/test_tokx.c 随机对拍）。
 */
#include "tokx.h"

#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#define TKX_X86 1
#else
#define TKX_X86 0
#endif

typedef unsigned char u8;
typedef uint32_t u32;

#define TKX_VEC_DMAX 16   /* 向量路径支持的最大分隔符字节数；更大走位图标量 */
#define TKX_LANE_PAD 64  /* 向量 lane 整块写的尾部安全垫（字节） */

/* -------------------------------------------------------------------------- */
/* 运行时分发                                                                  */
/* -------------------------------------------------------------------------- */
static int g_tkx_impl = 0; /* 0=未探测 1=avx512 2=avx2 3=scalar */

static int tkx_select(void) {
    if (g_tkx_impl) return g_tkx_impl;
#if TKX_X86
    __builtin_cpu_init();
    if (__builtin_cpu_supports("avx512f") &&
        __builtin_cpu_supports("avx512bw") &&
        __builtin_cpu_supports("avx512vbmi2")) {
        g_tkx_impl = 1;
    } else if (__builtin_cpu_supports("avx2")) {
        g_tkx_impl = 2;
    } else {
        g_tkx_impl = 3;
    }
#else
    g_tkx_impl = 3;
#endif
    return g_tkx_impl;
}

const char *tkx_impl(void) {
    switch (tkx_select()) {
        case 1: return "avx512";
        case 2: return "avx2";
        default: return "scalar";
    }
}

void tkx_test_force_impl(int impl) {
    if (impl >= 1 && impl <= 3) g_tkx_impl = impl;
}

void tkx_build_mask(unsigned char mask[256], const char *delims, size_t nd) {
    memset(mask, 0, 256);
    for (size_t i = 0; i < nd; ++i)
        mask[(unsigned char)delims[i]] = 1;
}

/* -------------------------------------------------------------------------- */
/* 标量位图路径（语义基准；任意大小分隔符集合）                                  */
/* -------------------------------------------------------------------------- */
static size_t count_scalar(const u8 *s, size_t n, const u8 *mask, size_t *sep_bytes) {
    size_t w = 0, dc = 0;
    int in = 0;
    for (size_t i = 0; i < n; ++i) {
        if (mask[s[i]]) { dc++; in = 0; }
        else if (!in) { w++; in = 1; }
    }
    if (sep_bytes) *sep_bytes = dc;
    return w;
}

static size_t index_scalar(const u8 *s, size_t n, const u8 *mask,
                          u32 *st, size_t cap) {
    size_t w = 0;
    int prev_sep = 1; /* 串首前视为分隔：位置 0 非分隔即词首 */
    for (size_t i = 0; i < n; ++i) {
        int isd = mask[s[i]];
        if (!isd && prev_sep) {
            if (w >= cap) return (size_t)-1;
            st[w++] = (u32)i;
        }
        prev_sep = isd;
    }
    return w;
}

static size_t pack_scalar(const u8 *s, size_t n, const u8 *mask,
                         u32 *off, size_t cap_off, u8 *pay) {
    u32 w = 0, po = 0;
    int in = 0;
    if (cap_off < 1) return (size_t)-1;
    off[0] = 0;
    for (size_t i = 0; i < n; ++i) {
        u8 c = s[i];
        if (mask[c]) {
            if (in) {
                if ((size_t)(w + 1) >= cap_off) return (size_t)-1;
                off[++w] = po;
                in = 0;
            }
        } else {
            pay[po++] = c;
            in = 1;
        }
    }
    if (in) {
        if ((size_t)(w + 1) >= cap_off) return (size_t)-1;
        off[++w] = po;
    }
    return w;
}

/* 尾部不足一个向量块时的逐字节判定（分隔符以字节集合直接比较）。 */
static int tail_is_delim(const u8 c, const u8 *d, size_t nd) {
    for (size_t k = 0; k < nd; ++k)
        if (c == d[k]) return 1;
    return 0;
}

/* -------------------------------------------------------------------------- */
/* AVX2 路径                                                                    */
/* -------------------------------------------------------------------------- */
#if TKX_X86
/* PSHUFB 压缩控制表：ctl[m] 把 keep 掩码 m 中置位的源字节压到 lane 低端。
 * 65536 项 x 16B = 1MiB 静态只读表，进程内所有切分复用，不计每次堆分配。 */
static __m128i g_tkx_ctl[65536] __attribute__((aligned(16)));
static int g_tkx_ctl_ready = 0;

static void tkx_ctl_init(void) {
    if (g_tkx_ctl_ready) return;
    for (unsigned m = 0; m < 65536u; ++m) {
        u8 ctl[16];
        int k = 0;
        for (int j = 0; j < 16; ++j)
            if (m & (1u << j)) ctl[k++] = (u8)j;
        for (int j = k; j < 16; ++j) ctl[j] = 0x80; /* PSHUFB 高位=1 -> 置零 */
        g_tkx_ctl[m] = _mm_loadu_si128((const __m128i *)ctl);
    }
    g_tkx_ctl_ready = 1;
}

__attribute__((target("avx2")))
static unsigned tkx_block_mask_avx2(const __m256i v, const __m256i *vd, size_t nd) {
    unsigned m = 0;
    for (size_t k = 0; k < nd; ++k)
        m |= (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, vd[k]));
    return m;
}

__attribute__((target("avx2")))
static size_t count_avx2(const u8 *s, size_t n, const u8 *d, size_t nd,
                       size_t *sep_bytes) {
    u32 w = 0;
    size_t dc = 0;
    int prev_sep = 1;
    __m256i vd[TKX_VEC_DMAX];
    for (size_t k = 0; k < nd; ++k) vd[k] = _mm256_set1_epi8((char)d[k]);

    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(s + i));
        unsigned m = tkx_block_mask_avx2(v, vd, nd);
        dc += (size_t)__builtin_popcount(m);
        unsigned sb = (~m) & ((m << 1) | (prev_sep ? 1u : 0u));
        w += (u32)__builtin_popcount(sb);
        prev_sep = (m & (1u << 31)) ? 1 : 0;
    }
    for (; i < n; ++i) {
        int isd = tail_is_delim(s[i], d, nd);
        dc += (size_t)isd;
        if (!isd && prev_sep) w++;
        prev_sep = isd;
    }
    if (sep_bytes) *sep_bytes = dc;
    return w;
}

__attribute__((target("avx2")))
static size_t index_avx2(const u8 *s, size_t n, const u8 *d, size_t nd,
                        u32 *st, size_t cap) {
    u32 w = 0;
    int prev_sep = 1;
    __m256i vd[TKX_VEC_DMAX];
    for (size_t k = 0; k < nd; ++k) vd[k] = _mm256_set1_epi8((char)d[k]);

    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(s + i));
        unsigned m = tkx_block_mask_avx2(v, vd, nd);
        unsigned sb = (~m) & ((m << 1) | (prev_sep ? 1u : 0u));
        unsigned e = sb;
        while (e) {
            int j = __builtin_ctz(e);
            e &= e - 1;
            if ((size_t)w >= cap) return (size_t)-1;
            st[w++] = (u32)(i + (size_t)j);
        }
        prev_sep = (m & (1u << 31)) ? 1 : 0;
    }
    for (; i < n; ++i) {
        int isd = tail_is_delim(s[i], d, nd);
        if (!isd && prev_sep) {
            if ((size_t)w >= cap) return (size_t)-1;
            st[w++] = (u32)i;
        }
        prev_sep = isd;
    }
    return w;
}

__attribute__((target("avx2")))
static size_t pack_avx2(const u8 *s, size_t n, const u8 *d, size_t nd,
                       u32 *off, size_t cap_off, u8 *pay) {
    tkx_ctl_init();
    u32 w = 0, po = 0;
    int in = 0;
    off[0] = 0;
    __m256i vd[TKX_VEC_DMAX];
    for (size_t k = 0; k < nd; ++k) vd[k] = _mm256_set1_epi8((char)d[k]);

    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(s + i));
        unsigned m = tkx_block_mask_avx2(v, vd, nd);
        u32 po0 = po;

        /* 块首字节就是分隔符，且上一块停在词中：该分隔符结束上一词。 */
        if ((m & 1u) && in) {
            if ((size_t)(w + 1) >= cap_off) return (size_t)-1;
            off[++w] = po0;
            in = 0;
        }
        /* 块内词结束事件：分隔位 j 且前一字节非分隔（j>=1；j=0 已处理）。
         * 该词在压实载荷中的结束偏移 = po0 + j - 块内 j 前分隔字节数。 */
        unsigned em = (m & ~(m << 1)) & 0xfffffffeu;
        unsigned e = em;
        while (e) {
            int j = __builtin_ctz(e);
            e &= e - 1;
            unsigned pre = m & ((1u << j) - 1u);
            u32 bo = po0 + (u32)j - (u32)__builtin_popcount(pre);
            if ((size_t)(w + 1) >= cap_off) return (size_t)-1;
            off[++w] = bo;
        }

        /* 压缩两个 128 位 lane 的非分隔字节并顺序写入。 */
        unsigned keep_lo = (~m) & 0xffffu;
        unsigned keep_hi = (~(m >> 16)) & 0xffffu;
        __m256i ctl = _mm256_set_m128i(g_tkx_ctl[keep_hi], g_tkx_ctl[keep_lo]);
        __m256i cp = _mm256_shuffle_epi8(v, ctl);
        _mm_storeu_si128((__m128i *)(pay + po), _mm256_castsi256_si128(cp));
        unsigned k0 = (unsigned)__builtin_popcount(keep_lo);
        _mm_storeu_si128((__m128i *)(pay + po + k0),
                         _mm256_extracti128_si256(cp, 1));
        po += (u32)(32 - (unsigned)__builtin_popcount(m));
        in = (m & (1u << 31)) ? 0 : 1;
    }
    for (; i < n; ++i) {
        u8 c = s[i];
        int isd = tail_is_delim(c, d, nd);
        if (isd) {
            if (in) {
                if ((size_t)(w + 1) >= cap_off) return (size_t)-1;
                off[++w] = po;
                in = 0;
            }
        } else {
            pay[po++] = c;
            in = 1;
        }
    }
    if (in) {
        if ((size_t)(w + 1) >= cap_off) return (size_t)-1;
        off[++w] = po;
    }
    return w;
}

/* -------------------------------------------------------------------------- */
/* AVX-512 路径（64 字节/块，掩码直接来自比较；VBMI2 压缩存储）                 */
/* -------------------------------------------------------------------------- */
__attribute__((target("avx512f,avx512bw,avx512vbmi2")))
static uint64_t tkx_block_mask_avx512(const __m512i v, const __m512i *vd, size_t nd) {
    __mmask64 msk = 0;
    for (size_t k = 0; k < nd; ++k)
        msk |= _mm512_cmpeq_epi8_mask(v, vd[k]);
    return (uint64_t)msk;
}

__attribute__((target("avx512f,avx512bw,avx512vbmi2")))
static size_t count_avx512(const u8 *s, size_t n, const u8 *d, size_t nd,
                          size_t *sep_bytes) {
    u32 w = 0;
    size_t dc = 0;
    int prev_sep = 1;
    __m512i vd[TKX_VEC_DMAX];
    for (size_t k = 0; k < nd; ++k) vd[k] = _mm512_set1_epi8((char)d[k]);

    size_t i = 0;
    for (; i + 64 <= n; i += 64) {
        __m512i v = _mm512_loadu_si512((const void *)(s + i));
        uint64_t m = tkx_block_mask_avx512(v, vd, nd);
        dc += (size_t)__builtin_popcountll(m);
        uint64_t sb = (~m) & ((m << 1) | (prev_sep ? 1ULL : 0ULL));
        w += (u32)__builtin_popcountll(sb);
        prev_sep = (m & (1ULL << 63)) ? 1 : 0;
    }
    for (; i < n; ++i) {
        int isd = tail_is_delim(s[i], d, nd);
        dc += (size_t)isd;
        if (!isd && prev_sep) w++;
        prev_sep = isd;
    }
    if (sep_bytes) *sep_bytes = dc;
    return w;
}

__attribute__((target("avx512f,avx512bw,avx512vbmi2")))
static size_t index_avx512(const u8 *s, size_t n, const u8 *d, size_t nd,
                          u32 *st, size_t cap) {
    u32 w = 0;
    int prev_sep = 1;
    __m512i vd[TKX_VEC_DMAX];
    for (size_t k = 0; k < nd; ++k) vd[k] = _mm512_set1_epi8((char)d[k]);

    size_t i = 0;
    for (; i + 64 <= n; i += 64) {
        __m512i v = _mm512_loadu_si512((const void *)(s + i));
        uint64_t m = tkx_block_mask_avx512(v, vd, nd);
        uint64_t sb = (~m) & ((m << 1) | (prev_sep ? 1ULL : 0ULL));
        uint64_t e = sb;
        while (e) {
            int j = __builtin_ctzll(e);
            e &= e - 1;
            if ((size_t)w >= cap) return (size_t)-1;
            st[w++] = (u32)(i + (size_t)j);
        }
        prev_sep = (m & (1ULL << 63)) ? 1 : 0;
    }
    for (; i < n; ++i) {
        int isd = tail_is_delim(s[i], d, nd);
        if (!isd && prev_sep) {
            if ((size_t)w >= cap) return (size_t)-1;
            st[w++] = (u32)i;
        }
        prev_sep = isd;
    }
    return w;
}

__attribute__((target("avx512f,avx512bw,avx512vbmi2")))
static size_t pack_avx512(const u8 *s, size_t n, const u8 *d, size_t nd,
                         u32 *off, size_t cap_off, u8 *pay) {
    u32 w = 0, po = 0;
    int in = 0;
    off[0] = 0;
    __m512i vd[TKX_VEC_DMAX];
    for (size_t k = 0; k < nd; ++k) vd[k] = _mm512_set1_epi8((char)d[k]);

    size_t i = 0;
    for (; i + 64 <= n; i += 64) {
        __m512i v = _mm512_loadu_si512((const void *)(s + i));
        uint64_t m = tkx_block_mask_avx512(v, vd, nd);
        u32 po0 = po;

        if ((m & 1ULL) && in) {
            if ((size_t)(w + 1) >= cap_off) return (size_t)-1;
            off[++w] = po0;
            in = 0;
        }
        uint64_t em = (m & ~(m << 1)) & ~1ULL;
        uint64_t e = em;
        while (e) {
            int j = __builtin_ctzll(e);
            e &= e - 1;
            uint64_t pre = m & ((1ULL << j) - 1ULL);
            u32 bo = po0 + (u32)j - (u32)__builtin_popcountll(pre);
            if ((size_t)(w + 1) >= cap_off) return (size_t)-1;
            off[++w] = bo;
        }

        __mmask64 keep = (__mmask64)(~m);
        _mm512_mask_compressstoreu_epi8(pay + po, keep, v);
        po += (u32)(64 - (unsigned)__builtin_popcountll(m));
        in = (m & (1ULL << 63)) ? 0 : 1;
    }
    for (; i < n; ++i) {
        u8 c = s[i];
        int isd = tail_is_delim(c, d, nd);
        if (isd) {
            if (in) {
                if ((size_t)(w + 1) >= cap_off) return (size_t)-1;
                off[++w] = po;
                in = 0;
            }
        } else {
            pay[po++] = c;
            in = 1;
        }
    }
    if (in) {
        if ((size_t)(w + 1) >= cap_off) return (size_t)-1;
        off[++w] = po;
    }
    return w;
}
#endif /* TKX_X86 */

/* -------------------------------------------------------------------------- */
/* 公共 API                                                                    */
/* -------------------------------------------------------------------------- */
size_t tkx_count_words(const char *s, size_t n, const char *delims, size_t nd,
                       size_t *sep_bytes) {
    if (!s || !delims) return (size_t)-1;
    if (n > UINT32_MAX) return (size_t)-1;
    if (nd == 0) {
        /* 空分隔符集合：整串唯一的词（n==0 时为一个空词）。 */
        if (sep_bytes) *sep_bytes = 0;
        return 1;
    }
    unsigned char mask[256];
    tkx_build_mask(mask, delims, nd);
    int impl = tkx_select();
#if TKX_X86
    if (impl == 1 && nd <= TKX_VEC_DMAX)
        return count_avx512((const u8 *)s, n, (const u8 *)delims, nd, sep_bytes);
    if (impl == 2 && nd <= TKX_VEC_DMAX)
        return count_avx2((const u8 *)s, n, (const u8 *)delims, nd, sep_bytes);
#endif
    return count_scalar((const u8 *)s, n, mask, sep_bytes);
}

size_t tkx_index(const char *s, size_t n, const char *delims, size_t nd,
                uint32_t *st, size_t cap) {
    if (!s || !delims || !st) return (size_t)-1;
    if (n > UINT32_MAX) return (size_t)-1;
    if (nd == 0) {
        if (cap < 1) return (size_t)-1;
        st[0] = 0;
        return 1;
    }
    unsigned char mask[256];
    tkx_build_mask(mask, delims, nd);
    int impl = tkx_select();
#if TKX_X86
    if (impl == 1 && nd <= TKX_VEC_DMAX)
        return index_avx512((const u8 *)s, n, (const u8 *)delims, nd, st, cap);
    if (impl == 2 && nd <= TKX_VEC_DMAX)
        return index_avx2((const u8 *)s, n, (const u8 *)delims, nd, st, cap);
#endif
    return index_scalar((const u8 *)s, n, mask, st, cap);
}

size_t tkx_pack(const char *s, size_t n, const char *delims, size_t nd,
               uint32_t *off, size_t cap_off, unsigned char *pay) {
    if (!s || !delims || !off || !pay) return (size_t)-1;
    if (n > UINT32_MAX) return (size_t)-1;
    if (cap_off < 1) return (size_t)-1;
    if (nd == 0) {
        /* 空集合：整串一个词，载荷即原串。 */
        off[0] = 0;
        off[1] = (u32)n;
        if (n) memcpy(pay, s, n);
        return 1;
    }
    unsigned char mask[256];
    tkx_build_mask(mask, delims, nd);
    int impl = tkx_select();
#if TKX_X86
    if (impl == 1 && nd <= TKX_VEC_DMAX)
        return pack_avx512((const u8 *)s, n, (const u8 *)delims, nd, off, cap_off, pay);
    if (impl == 2 && nd <= TKX_VEC_DMAX)
        return pack_avx2((const u8 *)s, n, (const u8 *)delims, nd, off, cap_off, pay);
#endif
    return pack_scalar((const u8 *)s, n, mask, off, cap_off, pay);
}

int tkx_cut_blob(const char *s, size_t n, const char *delims, size_t nd,
                 void **out_blob, size_t *out_len) {
    if (!out_blob || !out_len || !s || !delims) return -1;
    *out_blob = NULL;
    *out_len = 0;
    if (n > UINT32_MAX) return -1;

    size_t sep_bytes = 0;
    size_t w = tkx_count_words(s, n, delims, nd, &sep_bytes);
    if (w == (size_t)-1) return -1;

    size_t payload_len = n - sep_bytes;
    size_t off_bytes = (w + 1) * sizeof(u32);
    /* 尾部安全垫：向量 lane 整块写可能在有效载荷之后写若干零字节。 */
    size_t total = sizeof(tkx_blob_hdr) + off_bytes + payload_len + TKX_LANE_PAD;
    if (total < sizeof(tkx_blob_hdr) + off_bytes + payload_len) return -1; /* 溢出兜底 */

    void *b = malloc(total);
    if (!b) return -1;

    tkx_blob_hdr *h = (tkx_blob_hdr *)b;
    h->magic = TOKX_MAGIC;
    h->version = TOKX_VERSION;
    h->n = (u32)n;
    h->w = (u32)w;
    h->payload_len = (u32)payload_len;
    h->flags = 0;

    u32 *off = (u32 *)((char *)b + sizeof(tkx_blob_hdr));
    u8 *pay = (u8 *)((char *)off + off_bytes);

    size_t pw = tkx_pack(s, n, delims, nd, off, w + 1, pay);
    if (pw == (size_t)-1 || pw != w) {
        free(b);
        return -1;
    }
    pay[payload_len] = 0;

    *out_blob = b;
    /* 逻辑长度到 NUL 为止；PAD 是向量写安全区，不纳入 marshal 长度。 */
    *out_len = sizeof(tkx_blob_hdr) + off_bytes + payload_len + 1;
    return 0;
}

void tkx_blob_free(void *blob) {
    free(blob);
}
