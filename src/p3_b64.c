/*
 * 标准 Base64（RFC 4648，'=' 填充）编码器。
 *
 * 需求：3600 字符单次 < 1 µs、10 MB < 2 ms、比原实现快 20 倍以上，
 * 峰值堆占用不超过输出的 20%，输出恒为 4 的倍数、末尾 '=' 数正确。
 *
 * 做法：
 *   1. 编码内核按 CPU 选档：AVX-512 VBMI（48 字节 -> 64 字符）/
 *      AVX2（24 字节 -> 32 字符）/ 标量。三个内核共用同一段标量收尾，
 *      所以任意长度（包括 1、2 字节尾巴）都正确，且结果逐字节一致。
 *   2. 只写调用方的输出缓冲：不做中间拷贝，输出缓冲之外只用一个 NUL。
 *      峰值内存 = 输出本身（+ 定长常量表），不随输入额外分配。
 *   3. p3_b64_encode_str 保留原来的 C 字符串语义（遇内嵌 NUL 截断），
 *      只是内部换成新内核；新增按字节+长度处理的接口给导出表使用。
 */
#include "perf3.h"
#include "p3_b64.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__x86_64__) || defined(__i386__)
#define P3_X86 1
#include <immintrin.h>
#else
#define P3_X86 0
#endif

static const char B64C[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* ---------- 标量核心（也是 SIMD 内核的收尾） ---------- */
static size_t b64_scalar(const unsigned char *s, size_t n, char *o) {
    size_t i = 0, k = 0;
    for (; i + 3 <= n; i += 3) {
        uint32_t x = ((uint32_t)s[i] << 16) | ((uint32_t)s[i + 1] << 8) | s[i + 2];
        o[k++] = B64C[(x >> 18) & 63];
        o[k++] = B64C[(x >> 12) & 63];
        o[k++] = B64C[(x >> 6) & 63];
        o[k++] = B64C[x & 63];
    }
    if (i < n) {
        uint32_t x = (uint32_t)s[i] << 16;
        if (i + 1 < n) x |= (uint32_t)s[i + 1] << 8;
        o[k++] = B64C[(x >> 18) & 63];
        o[k++] = B64C[(x >> 12) & 63];
        o[k++] = (i + 1 < n) ? B64C[(x >> 6) & 63] : '=';
        o[k++] = '=';
    }
    return k;
}

#if P3_X86

/* ---------- AVX2：24 字节 -> 32 字符 ---------- */
__attribute__((target("avx2")))
static size_t b64_avx2(const unsigned char *s, size_t n, char *o) {
    size_t groups = n / 3, g = 0;
    const __m256i m0 = _mm256_set1_epi32(0x0fc0fc00);
    const __m256i m1 = _mm256_set1_epi32(0x04000040);
    const __m256i m2 = _mm256_set1_epi32(0x003f03f0);
    const __m256i m3 = _mm256_set1_epi32(0x01000010);
    const __m256i c51 = _mm256_set1_epi8(51);
    const __m256i c25 = _mm256_set1_epi8(25);
    const __m128i lut128 = _mm_setr_epi8(65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0);
    const __m128i shuf128 = _mm_set_epi8(10,11,9,10,7,8,6,7,4,5,3,4,1,2,0,1);
    const __m256i lut = _mm256_broadcastsi128_si256(lut128);
    const __m256i shuf = _mm256_broadcastsi128_si256(shuf128);
    for (; g + 10 <= groups; g += 8) {
        const unsigned char *p = s + g * 3;
        __m128i lo = _mm_loadu_si128((const __m128i *)p);
        __m128i hi = _mm_loadu_si128((const __m128i *)(p + 12));
        __m256i v = _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
        v = _mm256_shuffle_epi8(v, shuf);
        __m256i t0 = _mm256_and_si256(v, m0);
        __m256i t1 = _mm256_mulhi_epu16(t0, m1);
        __m256i t2 = _mm256_and_si256(v, m2);
        __m256i t3 = _mm256_mullo_epi16(t2, m3);
        v = _mm256_or_si256(t1, t3);
        __m256i idx = _mm256_subs_epu8(v, c51);
        __m256i mask = _mm256_cmpgt_epi8(v, c25);
        idx = _mm256_sub_epi8(idx, mask);
        v = _mm256_add_epi8(v, _mm256_shuffle_epi8(lut, idx));
        _mm256_storeu_si256((__m256i *)(o + g * 4), v);
    }
    return b64_scalar(s + g * 3, n - g * 3, o + g * 4) + g * 4;
}

/* AVX2 尾巴：8 组（24 字节）-> 32 字符。处理 AVX-512 主循环剩下的 8–15 组，
 * 避免小输入（导出表的短行）落入逐组标量。 */
__attribute__((target("avx2")))
static void b64_avx2_8(const unsigned char *p, char *o) {
    const __m256i m0 = _mm256_set1_epi32(0x0fc0fc00);
    const __m256i m1 = _mm256_set1_epi32(0x04000040);
    const __m256i m2 = _mm256_set1_epi32(0x003f03f0);
    const __m256i m3 = _mm256_set1_epi32(0x01000010);
    const __m256i c51 = _mm256_set1_epi8(51);
    const __m256i c25 = _mm256_set1_epi8(25);
    const __m128i lut128 = _mm_setr_epi8(65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0);
    const __m128i shuf128 = _mm_set_epi8(10,11,9,10,7,8,6,7,4,5,3,4,1,2,0,1);
    const __m256i lut = _mm256_broadcastsi128_si256(lut128);
    const __m256i shuf = _mm256_broadcastsi128_si256(shuf128);
    __m128i lo = _mm_loadu_si128((const __m128i *)p);
    __m128i hi = _mm_loadu_si128((const __m128i *)(p + 12));
    __m256i v = _mm256_inserti128_si256(_mm256_castsi128_si256(lo), hi, 1);
    v = _mm256_shuffle_epi8(v, shuf);
    __m256i t1 = _mm256_mulhi_epu16(_mm256_and_si256(v, m0), m1);
    __m256i t3 = _mm256_mullo_epi16(_mm256_and_si256(v, m2), m3);
    v = _mm256_or_si256(t1, t3);
    __m256i idx = _mm256_sub_epi8(_mm256_subs_epu8(v, c51), _mm256_cmpgt_epi8(v, c25));
    v = _mm256_add_epi8(v, _mm256_shuffle_epi8(lut, idx));
    _mm256_storeu_si256((__m256i *)o, v);
}

__attribute__((target("avx512f,avx512bw,avx512vl,avx512vbmi")))
static inline void b64_avx512_16(const unsigned char *p, char *o, __m512i lut,
                                 __m512i idxv, __m512i m0, __m512i m1,
                                 __m512i m2, __m512i m3, __m512i c51,
                                 __m512i c25) {
    __m512i v = _mm512_castsi128_si512(_mm_loadu_si128((const __m128i *)p));
    v = _mm512_inserti32x4(v, _mm_loadu_si128((const __m128i *)(p + 16)), 1);
    v = _mm512_inserti32x4(v, _mm_loadu_si128((const __m128i *)(p + 32)), 2);
    v = _mm512_permutexvar_epi8(idxv, v);
    __m512i t0 = _mm512_and_si512(v, m0);
    __m512i t1 = _mm512_mulhi_epu16(t0, m1);
    __m512i t2 = _mm512_and_si512(v, m2);
    __m512i t3 = _mm512_mullo_epi16(t2, m3);
    v = _mm512_or_si512(t1, t3);
    __m512i idx = _mm512_subs_epu8(v, c51);
    __mmask64 mask = _mm512_cmpgt_epi8_mask(v, c25);
    idx = _mm512_mask_sub_epi8(idx, mask, idx, _mm512_set1_epi8(-1));
    v = _mm512_add_epi8(v, _mm512_permutexvar_epi8(idx, lut));
    _mm512_storeu_si512((void *)o, v);
}

__attribute__((target("avx512f,avx512bw,avx512vl,avx512vbmi")))
static size_t b64_avx512(const unsigned char *s, size_t n, char *o) {
    size_t groups = n / 3, g = 0;
    const __m512i m0 = _mm512_set1_epi32(0x0fc0fc00);
    const __m512i m1 = _mm512_set1_epi32(0x04000040);
    const __m512i m2 = _mm512_set1_epi32(0x003f03f0);
    const __m512i m3 = _mm512_set1_epi32(0x01000010);
    const __m512i c51 = _mm512_set1_epi8(51);
    const __m512i c25 = _mm512_set1_epi8(25);
    static const signed char lut_b[64] __attribute__((aligned(64))) = {
        65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0,
        65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0,
        65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0,
        65,71,-4,-4,-4,-4,-4,-4,-4,-4,-4,-4,-19,-16,0,0};
    static const signed char idx_b[64] __attribute__((aligned(64))) = {
        1,0,2,1,4,3,5,4,7,6,8,7,10,9,11,10,
        13,12,14,13,16,15,17,16,19,18,20,19,22,21,23,22,
        25,24,26,25,28,27,29,28,31,30,32,31,34,33,35,34,
        37,36,38,37,40,39,41,40,43,42,44,43,46,45,47,46};
    const __m512i lut = _mm512_load_si512((const void *)lut_b);
    const __m512i idxv = _mm512_load_si512((const void *)idx_b);
    /* 主循环 3 路展开：每次 48 组（144 字节 -> 192 字符），
     * 三条依赖链并行，避免 vpermb/mul 的延迟把流水线卡住。 */
    for (; g + 48 <= groups; g += 48) {
        const unsigned char *p = s + g * 3;
        b64_avx512_16(p,      o + g * 4,      lut, idxv, m0, m1, m2, m3, c51, c25);
        b64_avx512_16(p + 48, o + g * 4 + 64, lut, idxv, m0, m1, m2, m3, c51, c25);
        b64_avx512_16(p + 96, o + g * 4 + 128, lut, idxv, m0, m1, m2, m3, c51, c25);
    }
    for (; g + 16 <= groups; g += 16)
        b64_avx512_16(s + g * 3, o + g * 4, lut, idxv, m0, m1, m2, m3, c51, c25);
    if (g + 10 <= groups) {  /* 该内核读 28 字节（p..p+27），剩 10 组（30 字节）才安全 */
        b64_avx2_8(s + g * 3, o + g * 4);
        g += 8;
    }
    return b64_scalar(s + g * 3, n - g * 3, o + g * 4) + g * 4;
}

#endif /* P3_X86 */

typedef size_t (*b64_fn)(const unsigned char *, size_t, char *);
static b64_fn g_fn = NULL;

static void pick_impl(void) {
#if P3_X86
    __builtin_cpu_init();
    /* P3_B64_CORE 可强制内核（scalar / avx2 / avx512），供验收验证回退路径 */
    const char *force = getenv("P3_B64_CORE");
    if (force && !strcmp(force, "scalar")) { g_fn = b64_scalar; return; }
    if (force && !strcmp(force, "avx2") && __builtin_cpu_supports("avx2")) {
        g_fn = b64_avx2;
        return;
    }
    if (force && !strcmp(force, "avx512") && __builtin_cpu_supports("avx512f") &&
        __builtin_cpu_supports("avx512bw") && __builtin_cpu_supports("avx512vbmi")) {
        g_fn = b64_avx512;
        return;
    }
    if (__builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw") &&
        __builtin_cpu_supports("avx512vbmi")) {
        g_fn = b64_avx512;
        return;
    }
    if (__builtin_cpu_supports("avx2")) {
        g_fn = b64_avx2;
        return;
    }
#endif
    g_fn = b64_scalar;
}

const char *p3_b64_impl(void) {
    if (!g_fn) pick_impl();
    return g_fn == b64_scalar ? "scalar" : (g_fn == b64_avx512 ? "avx512" : "avx2");
}

size_t p3_b64_encode_bound(size_t n) {
    /* n + 2 在 size_t 上限附近会溢出，先算 4*(n/3) 再补尾巴 */
    size_t q = n / 3, r = n % 3;
    if (q > (SIZE_MAX - 4) / 4) return (size_t)-1;
    return q * 4 + (r ? 4 : 0);
}

size_t p3_b64_encode_bytes(const void *src, size_t n, char *out, size_t cap) {
    if (!out || !cap) return 0;
    size_t need = p3_b64_encode_bound(n);
    if (!g_fn) pick_impl();
    if (need > cap - 1) {
        /*
         * 容量不足：只写能完整容纳的 4 字符组，保持 4 的倍数。
         * 注意不能在解码中途把 need 的尾巴（'='）混进来——这里直接按组截断。
         */
        size_t groups = (cap - 1) / 4;
        size_t complete = n / 3;
        if (groups >= complete + (n % 3 ? 1 : 0)) {
            size_t k = g_fn((const unsigned char *)src, n, out);
            out[k] = 0;
            return k;
        }
        size_t full = groups < complete ? groups : complete;
        size_t k = 0;
        if (full) k = g_fn((const unsigned char *)src, full * 3, out);
        if (groups > complete && groups == complete + 1) {
            /* 恰好还剩 4 个字符的位置：写带 '=' 的尾巴 */
            k = g_fn((const unsigned char *)src, n, out);
        }
        out[k] = 0;
        return k;
    }
    size_t k = g_fn((const unsigned char *)src, n, out);
    out[k] = 0;
    return k;
}

size_t p3_b64_encode_str(const char *s, char *out, size_t cap) {
    /* 保留原 C 字符串语义：到第一个 NUL 为止 */
    return p3_b64_encode_bytes(s, strlen(s), out, cap);
}

/* ---------- 解码（验收用，正确性对账） ---------- */

static int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

size_t p3_b64_decode_bytes(const char *src, size_t n, void *out, size_t cap) {
    unsigned char *o = (unsigned char *)out;
    size_t k = 0, nq = 0;          /* nq = 目前已收的 6-bit 位组数 */
    uint32_t acc = 0;
    int pad = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') continue;
        if (c == '=') { pad++; continue; }
        if (pad) return (size_t)-1;          /* 填充必须只在末尾 */
        int v = b64_val(c);
        if (v < 0) return (size_t)-1;
        acc = (acc << 6) | (uint32_t)v;
        if (++nq == 4) {
            if (k + 3 > cap) return (size_t)-1;
            o[k++] = (unsigned char)(acc >> 16);
            o[k++] = (unsigned char)(acc >> 8);
            o[k++] = (unsigned char)acc;
            acc = 0;
            nq = 0;
        }
    }
    /* 收尾：合法长度（含填充）为 4 的倍数，且剩余位组只能是 2 或 3 */
    if ((nq + (size_t)pad) % 4 != 0 && (nq + (size_t)pad) != 0) return (size_t)-1;
    if (nq == 1) return (size_t)-1;
    if (nq == 2) {
        if (pad > 2) return (size_t)-1;
        if (k + 1 > cap) return (size_t)-1;
        o[k++] = (unsigned char)(acc >> 4);
    } else if (nq == 3) {
        if (pad != 1) return (size_t)-1;
        if (k + 2 > cap) return (size_t)-1;
        o[k++] = (unsigned char)(acc >> 10);
        o[k++] = (unsigned char)(acc >> 2);
    } else if (pad) {
        return (size_t)-1;               /* 4 个位组已收齐还有 '='，非法 */
    }
    if (k < cap) o[k] = 0;               /* 有余量才补 NUL，绝不覆写最后一个数据字节 */
    return k;
}
