/*
 * p3_upper.c —— 大写转换快内核（scalar / AVX2 / AVX-512 三档）。
 *
 * 设计要点：
 *   - 单趟读 + 单趟写，O(n)，无分支热路径（SIMD 掩码）；
 *   - 只处理完整向量，尾部用标量收尾，因此不会越界读写；
 *   - 不做任何堆分配；
 *   - target 属性 + __builtin_cpu_supports 运行时分派，同一份 .so
 *     在不支持 AVX-512/AVX2 的机器上自动回退标量；
 *   - 语义与原 p3_toupper_all（glibc C locale 的 toupper 逐字节表查）
 *     在所有字节值上一致：仅 ASCII a-z 减 0x20。
 */
#include "p3_upper.h"

#include <string.h>
#include <stdint.h>

#if defined(__GNUC__) && (defined(__x86_64__) || defined(__i386__))
#include <immintrin.h>
#define P3_X86_SIMD 1
#else
#define P3_X86_SIMD 0
#endif

typedef void (*p3_upper_fn)(char *s, size_t n);

/* ---------------- 标量档：单比较无分支 ---------------- */

static void p3_upper_scalar(char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        unsigned c = (unsigned char)s[i];
        /* c - 'a' 对 c<'a' 回绕成大正数，<=25 恰好等价于 a..z */
        unsigned in_range = (c - (unsigned)'a') <= 25u;
        unsigned delta = in_range ? 0x20u : 0u;
        s[i] = (char)(c - delta);
    }
}

unsigned char p3_upper_byte(unsigned char c) {
    unsigned u = c;
    return (unsigned char)(u - (((u - (unsigned)'a') <= 25u) ? 0x20u : 0u));
}

/* ---------------- AVX2 档：32 字节/轮 ---------------- */

#if P3_X86_SIMD
__attribute__((target("avx2")))
static void p3_upper_avx2(char *s, size_t n) {
    const __m256i below_a = _mm256_set1_epi8((char)('a' - 1)); /* 0x60 */
    const __m256i above_z = _mm256_set1_epi8((char)('z' + 1)); /* 0x7B */
    const __m256i flip = _mm256_set1_epi8((char)0x20);

    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        __m256i v = _mm256_loadu_si256((const __m256i *)(const void *)(s + i));
        /* 有符号字节比较；>=0x80 的字节为负，自动落在区间外 */
        __m256i ge_a = _mm256_cmpgt_epi8(v, below_a);        /* v > 'a'-1 */
        __m256i le_z = _mm256_cmpgt_epi8(above_z, v);        /* 'z'+1 > v */
        __m256i mask = _mm256_and_si256(ge_a, le_z);
        __m256i out = _mm256_xor_si256(v, _mm256_and_si256(mask, flip));
        _mm256_storeu_si256((__m256i *)(void *)(s + i), out);
    }
    for (; i < n; i++) s[i] = (char)p3_upper_byte((unsigned char)s[i]);
}

/* ---------------- AVX-512 档：64 字节/轮，掩码比较 ---------------- */

__attribute__((target("avx512f,avx512bw")))
static void p3_upper_avx512(char *s, size_t n) {
    const __m512i lo = _mm512_set1_epi8((char)'a');
    const __m512i hi = _mm512_set1_epi8((char)'z');

    size_t i = 0;
    for (; i + 64 <= n; i += 64) {
        __m512i v = _mm512_loadu_si512((const void *)(s + i));
        __mmask64 m = (_mm512_cmp_epi8_mask(v, lo, _MM_CMPINT_GE)
                     & _mm512_cmp_epi8_mask(v, hi, _MM_CMPINT_LE));
        /* 命中位减 0x20：a(0x61)->A(0x41) ... z(0x7A)->Z(0x5A) */
        v = _mm512_sub_epi8(v, _mm512_maskz_set1_epi8(m, (char)0x20));
        _mm512_storeu_si512((void *)(s + i), v);
    }
    for (; i < n; i++) s[i] = (char)p3_upper_byte((unsigned char)s[i]);
}
#endif /* P3_X86_SIMD */

/* ---------------- 分派与账本 ---------------- */

static p3_upper_fn g_fn = NULL;
static const char *g_core_name = "scalar";
static p3_upper_stats g_stats;

static p3_upper_fn p3_upper_resolve(const char *name) {
#if P3_X86_SIMD
    __builtin_cpu_init();
    if (name != NULL && name[0] != '\0' && strcmp(name, "auto") != 0) {
        if (strcmp(name, "scalar") == 0) return p3_upper_scalar;
        if (strcmp(name, "avx2") == 0 && __builtin_cpu_supports("avx2"))
            return p3_upper_avx2;
        if (strcmp(name, "avx512") == 0 &&
            __builtin_cpu_supports("avx512f") &&
            __builtin_cpu_supports("avx512bw"))
            return p3_upper_avx512;
        /* 强制档位不可用：落到自动分派 */
    }
    if (__builtin_cpu_supports("avx512f") &&
        __builtin_cpu_supports("avx512bw"))
        return p3_upper_avx512;
    if (__builtin_cpu_supports("avx2"))
        return p3_upper_avx2;
#else
    (void)name;
#endif
    return p3_upper_scalar;
}

const char *p3_upper_set_core(const char *name) {
    g_fn = p3_upper_resolve(name);
    if (g_fn == p3_upper_scalar) g_core_name = "scalar";
#if P3_X86_SIMD
    else if (g_fn == p3_upper_avx2) g_core_name = "avx2";
    else if (g_fn == p3_upper_avx512) g_core_name = "avx512";
#endif
    else g_core_name = "scalar";
    return g_core_name;
}

const char *p3_upper_core(void) {
    if (g_fn == NULL) p3_upper_set_core(NULL);
    return g_core_name;
}

void p3_upper_stats_reset(void) {
    memset(&g_stats, 0, sizeof g_stats);
}

void p3_upper_stats_get(p3_upper_stats *out) {
    if (out != NULL) *out = g_stats;
}

/* ---------------- 公开入口 ---------------- */

void p3_upper_inplace(char *s, size_t n) {
    if (s == NULL || n == 0) return;
    if (g_fn == NULL) p3_upper_set_core(NULL);
    g_stats.single_calls++;
    g_stats.chars += (unsigned long long)n;
    g_fn(s, n);
}

size_t p3_upper_into(const char *src, size_t n, char *dst, size_t cap) {
    if (src == NULL || dst == NULL) return (size_t)-1;
    if (cap < n + 1) return (size_t)-1;
    memcpy(dst, src, n);
    dst[n] = '\0';
    p3_upper_inplace(dst, n);
    return n;
}

size_t p3_upper_batch(const char *const *ptrs, const size_t *lens, size_t k) {
    if (ptrs == NULL || lens == NULL) return 0;
    if (g_fn == NULL) p3_upper_set_core(NULL);
    g_stats.batch_calls++;
    g_stats.strings += (unsigned long long)k;
    size_t total = 0;
    for (size_t i = 0; i < k; i++) {
        size_t n = lens[i];
        if (n != 0 && ptrs[i] != NULL) {
            g_fn((char *)(void *)ptrs[i], n);
            total += n;
        }
    }
    g_stats.chars += (unsigned long long)total;
    return total;
}

size_t p3_upper_batch_packed(char *blob, const size_t *offs,
                             const size_t *lens, size_t k) {
    if (blob == NULL || offs == NULL || lens == NULL) return 0;
    if (g_fn == NULL) p3_upper_set_core(NULL);
    g_stats.packed_calls++;
    g_stats.strings += (unsigned long long)k;
    size_t total = 0;
    for (size_t i = 0; i < k; i++) {
        size_t n = lens[i];
        if (n != 0) {
            g_fn(blob + offs[i], n);
            total += n;
        }
    }
    g_stats.chars += (unsigned long long)total;
    return total;
}
