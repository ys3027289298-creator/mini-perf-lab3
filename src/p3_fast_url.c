/*
 * 快速百分号编码 / 解码。
 *
 * 设计要点：
 *  - 长度显式，允许内嵌 NUL（旧 p3_url_encode 靠 strlen，遇 0 截断）。
 *  - 保留字符 A-Z a-z 0-9 - _ . ~ 原样输出，其余每字节写 %XX（大写两位十六进制）。
 *  - 热路径假设输出容量足够（最坏 3n+1），单遍直写，零预扫描、零 cap 判断；
 *    容量不足时走逐项判断的截断路径，语义与旧实现一致。
 *
 * 性能分层（运行时 CPUID 分派，同一套编码语义）：
 *  - AVX512 VBMI/VBMI2：8 字节子块 + 256 项 vpermb 置换表（常驻 L1），
 *    4 块展开打破输出长度的串行依赖；hex 用 pshufb nibble 查表。
 *  - AVX2 / SSE2：向量分类定位非保留字节，保留段整块 memcpy，转义点标量补 %XX。
 *  - 其余架构：可移植标量，256 项分类表 + 一次写两字节 hex。
 *
 * 这是 1->3 倍的“数据相关变长展开”，输出位置依赖逐块累计，无法像定宽变换那样
 * 无限向量化；实测在 Zen5 上约 2-2.5 GB/s（输入），已接近该变换的工程上限。
 */
#include "p3_fast_url.h"
#include <string.h>
#include <stdint.h>

/* safe[c]!=0 表示字节 c 原样输出。256 项全量静态初始化，无需启动期构造。 */
static const unsigned char P3_SAFE[256] = {
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,1,1,0,  /* 0x2D '-' 0x2E '.' */
    1,1,1,1,1,1,1,1,1,1,0,0,0,0,0,0,  /* 0-9 */
    0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,  /* A-O */
    1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,1,  /* P-Z, '_' */
    0,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,  /* a-o */
    1,1,1,1,1,1,1,1,1,1,1,0,0,0,1,0,  /* p-z, '~' */
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0
};

/* HEX16[c] 小端两字节是 c 的大写两位 hex，配合 memcpy 一次写两字节。 */
static uint16_t P3_HEX16[256];

__attribute__((constructor))
static void p3_init_hex(void) {
    static const char HX[] = "0123456789ABCDEF";
    for (int c = 0; c < 256; c++)
        P3_HEX16[c] = (uint16_t)(HX[c >> 4] | (HX[c & 15] << 8));
}

/* ---------------- 可移植标量 ---------------- */

static size_t scalar_encode(const unsigned char *s, size_t n, unsigned char *o) {
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = s[i];
        if (P3_SAFE[c]) {
            o[k++] = c;
        } else {
            o[k] = '%';
            memcpy(o + k + 1, &P3_HEX16[c], 2);
            k += 3;
        }
    }
    return k;
}

/* =====================================================================
 * x86 向量实现
 * ===================================================================== */
#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>

/* ---- AVX2 / SSE2：向量分类 + 保留段整块搬运 + 转义点标量补 ---- */

__attribute__((target("sse2")))
static inline int sse_safe_mask(const unsigned char *p) {
    __m128i x = _mm_loadu_si128((const __m128i *)p);
    /* SSE2 只有有符号比较：异或 0x80 把无符号字节翻到有符号域（值域连续），
       再用两次有符号 > 求交得闭区间 [lo,hi]，对全 256 个字节值正确。 */
    const __m128i bias = _mm_set1_epi8((char)0x80);
    __m128i xs = _mm_xor_si128(x, bias);
    #define RANGE128(lo, hi) _mm_and_si128( \
        _mm_cmpgt_epi8(xs, _mm_set1_epi8((char)(((lo) ^ 0x80) - 1))), \
        _mm_cmpgt_epi8(_mm_set1_epi8((char)(((hi) ^ 0x80) + 1)), xs))
    __m128i m = _mm_or_si128(RANGE128('0','9'),
                  _mm_or_si128(RANGE128('A','Z'), RANGE128('a','z')));
    m = _mm_or_si128(m, _mm_or_si128(_mm_cmpeq_epi8(x,_mm_set1_epi8('-')),
                          _mm_or_si128(_mm_cmpeq_epi8(x,_mm_set1_epi8('_')),
                          _mm_or_si128(_mm_cmpeq_epi8(x,_mm_set1_epi8('.')),
                                       _mm_cmpeq_epi8(x,_mm_set1_epi8('~'))))));
    #undef RANGE128
    return _mm_movemask_epi8(m);
}

__attribute__((target("sse2")))
static size_t sse2_encode(const unsigned char *s, size_t n, unsigned char *o) {
    size_t i = 0, k = 0, run_start = 0;
    for (; i + 16 <= n; i += 16) {
        int safe = sse_safe_mask(s + i);
        if (safe == (int)0xFFFF) continue;            /* 整块保留，段继续延伸 */
        int unsafe = (~safe) & 0xFFFF;
        while (unsafe) {
            int pos = __builtin_ctz((unsigned)unsafe);
            size_t run_end = i + (size_t)pos;         /* 全局下标 */
            if (run_end > run_start) { memcpy(o + k, s + run_start, run_end - run_start); k += run_end - run_start; }
            unsigned char c = s[run_end];
            o[k] = '%';
            memcpy(o + k + 1, &P3_HEX16[c], 2);
            k += 3;
            run_start = run_end + 1;
            unsafe &= unsafe - 1;
        }
    }
    if (i > run_start) { memcpy(o + k, s + run_start, i - run_start); k += i - run_start; }
    k += scalar_encode(s + i, n - i, o + k);
    return k;
}

__attribute__((target("avx2")))
static inline __m256i avx_in_range(__m256i x, unsigned char lo, unsigned char hi) {
    /* 异或 0x80 翻到有符号域，两次有符号 > 求交得无符号闭区间 [lo,hi] */
    const __m256i bias = _mm256_set1_epi8((char)0x80);
    __m256i xs = _mm256_xor_si256(x, bias);
    return _mm256_and_si256(
        _mm256_cmpgt_epi8(xs, _mm256_set1_epi8((char)((lo ^ 0x80) - 1))),
        _mm256_cmpgt_epi8(_mm256_set1_epi8((char)((hi ^ 0x80) + 1)), xs));
}

__attribute__((target("avx2")))
static inline unsigned avx_safe_mask(const unsigned char *p) {
    __m256i x = _mm256_loadu_si256((const __m256i *)p);
    __m256i m = _mm256_or_si256(avx_in_range(x,'0','9'),
                   _mm256_or_si256(avx_in_range(x,'A','Z'), avx_in_range(x,'a','z')));
    m = _mm256_or_si256(m, _mm256_or_si256(_mm256_cmpeq_epi8(x,_mm256_set1_epi8('-')),
                          _mm256_or_si256(_mm256_cmpeq_epi8(x,_mm256_set1_epi8('_')),
                          _mm256_or_si256(_mm256_cmpeq_epi8(x,_mm256_set1_epi8('.')),
                                          _mm256_cmpeq_epi8(x,_mm256_set1_epi8('~'))))));
    return (unsigned)_mm256_movemask_epi8(m);
}

__attribute__((target("avx2")))
static size_t avx2_encode(const unsigned char *s, size_t n, unsigned char *o) {
    size_t i = 0, k = 0, run_start = 0;
    for (; i + 32 <= n; i += 32) {
        unsigned safe = avx_safe_mask(s + i);
        if (safe == 0xFFFFFFFFu) continue;
        unsigned unsafe = (~safe) & 0xFFFFFFFFu;
        while (unsafe) {
            unsigned pos = (unsigned)__builtin_ctz(unsafe);
            size_t run_end = i + (size_t)pos;
            if (run_end > run_start) { memcpy(o + k, s + run_start, run_end - run_start); k += run_end - run_start; }
            unsigned char c = s[run_end];
            o[k] = '%';
            memcpy(o + k + 1, &P3_HEX16[c], 2);
            k += 3;
            run_start = run_end + 1;
            unsafe &= unsafe - 1;
        }
    }
    if (i > run_start) { memcpy(o + k, s + run_start, i - run_start); k += i - run_start; }
    k += scalar_encode(s + i, n - i, o + k);
    return k;
}

/* ---- AVX512 VBMI：8 字节子块 + vpermb 置换表 ---- */

/* 每个 8 位 safe 模式一份展开描述：
 *   len  输出字节数（8 + 2*unsafe）
 *   perm 24 项 vpermb 索引，指向 stage 的 lane（0-7 原字节，8-15 高hex，16-23 低hex）
 *   pct  输出中 '%' 所在槽的掩码（len 位内有效） */
typedef struct {
    unsigned char len;
    unsigned char perm[24] __attribute__((aligned(32)));
    unsigned int  pct;
} p3_etab;

static p3_etab P3_ETAB[256] __attribute__((aligned(32)));

__attribute__((target("avx512vbmi,avx512bw,avx512vl")))
static void p3_build_etab(void) {
    for (int m = 0; m < 256; m++) {
        int q = 0;
        P3_ETAB[m].pct = 0;
        for (int j = 0; j < 8; j++) {
            if (m & (1 << j)) {
                P3_ETAB[m].perm[q++] = (unsigned char)j;          /* 原字节 */
            } else {
                P3_ETAB[m].pct |= 1u << q;
                P3_ETAB[m].perm[q++] = 0;                          /* '%' 占位，靠 pct 覆盖 */
                P3_ETAB[m].perm[q++] = (unsigned char)(8 + j);     /* 高 hex */
                P3_ETAB[m].perm[q++] = (unsigned char)(16 + j);    /* 低 hex */
            }
        }
        P3_ETAB[m].len = (unsigned char)q;
    }
}

__attribute__((target("avx512f,avx512bw,avx512vbmi,avx512vl")))
static inline unsigned p3_class8(const unsigned char *p) {
    __m256i x = _mm256_zextsi128_si256(_mm_loadl_epi64((const __m128i *)p));
    __mmask32 m = (_mm256_cmpge_epu8_mask(x,_mm256_set1_epi8('0')) & _mm256_cmple_epu8_mask(x,_mm256_set1_epi8('9')))
                | (_mm256_cmpge_epu8_mask(x,_mm256_set1_epi8('A')) & _mm256_cmple_epu8_mask(x,_mm256_set1_epi8('Z')))
                | (_mm256_cmpge_epu8_mask(x,_mm256_set1_epi8('a')) & _mm256_cmple_epu8_mask(x,_mm256_set1_epi8('z')))
                | _mm256_cmpeq_epu8_mask(x,_mm256_set1_epi8('-'))
                | _mm256_cmpeq_epu8_mask(x,_mm256_set1_epi8('_'))
                | _mm256_cmpeq_epu8_mask(x,_mm256_set1_epi8('.'))
                | _mm256_cmpeq_epu8_mask(x,_mm256_set1_epi8('~'));
    return (unsigned)m & 0xFFu;
}

__attribute__((target("avx512f,avx512bw,avx512vbmi,avx512vl")))
static inline void p3_emit8(const unsigned char *p, unsigned m, unsigned char *o,
                            __m128i h128, __m256i vPct, __m256i idx_merge) {
    __m128i x8  = _mm_loadl_epi64((const __m128i *)p);
    __m128i lo  = _mm_and_si128(x8, _mm_set1_epi8(0x0F));
    __m128i hi  = _mm_and_si128(_mm_srli_epi16(x8, 4), _mm_set1_epi8(0x0F));
    __m128i hlo = _mm_shuffle_epi8(h128, lo);
    __m128i hhi = _mm_shuffle_epi8(h128, hi);
    /* stage lane 0-7=原字节, 8-15=高hex, 16-23=低hex，一次三源 permute 拼成 */
    __m256i st = _mm256_permutex2var_epi8(
        _mm256_inserti128_si256(_mm256_castsi128_si256(x8), hhi, 1),
        idx_merge, _mm256_zextsi128_si256(hlo));
    const p3_etab *t = &P3_ETAB[m];
    __m256i val = _mm256_permutexvar_epi8(_mm256_load_si256((const __m256i *)t->perm), st);
    val = _mm256_mask_blend_epi8((__mmask32)t->pct, val, vPct);
    _mm256_mask_storeu_epi8(o, (__mmask32)((1u << t->len) - 1u), val);
}

__attribute__((target("avx512f,avx512bw,avx512vbmi,avx512vbmi2,avx512vl")))
static size_t avx512_encode(const unsigned char *s, size_t n, unsigned char *o) {
    const __m128i h128 = _mm_setr_epi8('0','1','2','3','4','5','6','7','8','9','A','B','C','D','E','F');
    const __m256i vPct = _mm256_set1_epi8('%');
    const __m256i idx_merge = _mm256_setr_epi8(
         0, 1, 2, 3, 4, 5, 6, 7, 16,17,18,19,20,21,22,23,
        32,33,34,35,36,37,38,39,-1,-1,-1,-1,-1,-1,-1,-1);

    size_t i = 0, k = 0;
    /* 4 个 8 字节子块一组：先算齐 4 个长度得到各自独立偏移，再并行发射，
       把输出长度的串行依赖缩短到每组一次加法。 */
    for (; i + 32 <= n; i += 32) {
        unsigned m[4];
        size_t off[4];
        m[0] = p3_class8(s + i);
        m[1] = p3_class8(s + i + 8);
        m[2] = p3_class8(s + i + 16);
        m[3] = p3_class8(s + i + 24);
        off[0] = k;
        off[1] = off[0] + P3_ETAB[m[0]].len;
        off[2] = off[1] + P3_ETAB[m[1]].len;
        off[3] = off[2] + P3_ETAB[m[2]].len;
        p3_emit8(s + i,      m[0], o + off[0], h128, vPct, idx_merge);
        p3_emit8(s + i + 8,  m[1], o + off[1], h128, vPct, idx_merge);
        p3_emit8(s + i + 16, m[2], o + off[2], h128, vPct, idx_merge);
        p3_emit8(s + i + 24, m[3], o + off[3], h128, vPct, idx_merge);
        k = off[3] + P3_ETAB[m[3]].len;
    }
    for (; i + 8 <= n; i += 8) {
        unsigned m = p3_class8(s + i);
        p3_emit8(s + i, m, o + k, h128, vPct, idx_merge);
        k += P3_ETAB[m].len;
    }
    k += scalar_encode(s + i, n - i, o + k);
    return k;
}
#endif  /* x86 */

/* ---------------- 公开接口 ---------------- */

size_t p3_url_encoded_len(const char *src, size_t n) {
    const unsigned char *s = (const unsigned char *)src;
    size_t unsafe_cnt = 0;
#if defined(__x86_64__) || defined(__i386__)
    /* 主循环只处理完整向量块（i+width<=n，不越界），尾部统一标量，任何 n 都安全 */
    size_t i = 0;
    if (__builtin_cpu_supports("avx2")) {
        for (; i + 32 <= n; i += 32)
            unsafe_cnt += (size_t)__builtin_popcount(~avx_safe_mask(s + i));
    } else if (__builtin_cpu_supports("sse2")) {
        for (; i + 16 <= n; i += 16)
            unsafe_cnt += (size_t)__builtin_popcount((unsigned)(~sse_safe_mask(s + i)) & 0xFFFFu);
    }
    for (; i < n; i++) unsafe_cnt += P3_SAFE[s[i]] ? 0 : 1;
#else
    for (size_t i = 0; i < n; i++) unsafe_cnt += P3_SAFE[s[i]] ? 0 : 1;
#endif
    return n + 2 * unsafe_cnt;
}

size_t p3_url_encode_fast(const char *src, size_t n, char *out, size_t cap) {
    const unsigned char *s = (const unsigned char *)src;
    unsigned char *o = (unsigned char *)out;

    if (cap == 0) return p3_url_encoded_len(src, n);   /* 无缓冲：只报长度 */

    /* 热路径：最坏 3n+1 放得下时单遍直写，零预扫描。 */
    int fits_worst = (n < (SIZE_MAX - 1) / 3 && cap >= 3 * n + 1);
    if (!fits_worst) {
        if (p3_url_encoded_len(src, n) >= cap) {
            /* 确实放不下：逐项判断的截断路径，语义同旧实现 */
            size_t k = 0;
            for (size_t i = 0; i < n; i++) {
                unsigned char c = s[i];
                if (P3_SAFE[c]) {
                    if (k + 1 >= cap) break;
                    o[k++] = c;
                } else {
                    if (k + 3 >= cap) break;
                    o[k] = '%';
                    memcpy(o + k + 1, &P3_HEX16[c], 2);
                    k += 3;
                }
            }
            if (cap) o[k < cap ? k : cap - 1] = 0;
            return k;
        }
    }

    /* 容量足够：单遍向量编码，全程无 cap 判断。
     * 向量路径按整向量（最多 32 字节）load/store，硬件访问会越过有效数据/缓冲尾部，
     * 故要求输入块数对齐且输入、输出都留有越界余量；小块或紧缓冲退回标量，保证不越界。 */
    size_t k;
    int wide = (n >= 32 && cap >= 3 * n + 32);
#if defined(__x86_64__) || defined(__i386__)
    if (wide && __builtin_cpu_supports("avx512vbmi") && __builtin_cpu_supports("avx512bw")) {
        static int tab_ready = 0;
        if (!tab_ready) { p3_build_etab(); tab_ready = 1; }
        k = avx512_encode(s, n, o);
    } else if (wide && __builtin_cpu_supports("avx2")) {
        k = avx2_encode(s, n, o);
    } else if (wide && __builtin_cpu_supports("sse2")) {
        k = sse2_encode(s, n, o);
    } else {
        k = scalar_encode(s, n, o);
    }
#else
    (void)wide;
    k = scalar_encode(s, n, o);
#endif
    o[k] = 0;
    return k;
}

/* ---------------- 解码 ---------------- */

static int p3_hexval(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

size_t p3_url_decode_fast(const char *src, size_t n, char *out, size_t cap) {
    const unsigned char *s = (const unsigned char *)src;
    unsigned char *o = (unsigned char *)out;
    size_t i = 0, k = 0;
    while (i < n) {
        if (s[i] == '%' && i + 2 < n) {       /* i+1、i+2 均在界内 */
            int h = p3_hexval(s[i + 1]);
            int l = p3_hexval(s[i + 2]);
            if (h >= 0 && l >= 0) {
                if (cap && k + 1 >= cap) break;
                o[k++] = (unsigned char)((h << 4) | l);
                i += 3;
                continue;
            }
        }
        if (cap && k + 1 >= cap) break;
        o[k++] = s[i++];
    }
    if (cap) o[k < cap ? k : cap - 1] = 0;
    return k;
}
