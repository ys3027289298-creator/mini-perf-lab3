/*
 * p3_url_dec.c —— 严格百分号解码的高性能实现（mini-perf-lab3）。
 *
 * 三层结构，语义完全一致，运行时分发：
 *   1. 标量严格内核 urd_scalar：可移植回退，也是 SIMD 路径的尾巴处理；
 *      字面游程用 memcpy 整段搬运，热路径无堆分配。
 *   2. AVX-512（VBMI + VBMI2 + BW）双 64B 块内核 urd_avx512：
 *      - 每 64 字节用 cmpeq 找出所有 '%'，无转义块整块直写；
 *      - 三个错位窗口（+0/+1/+2）用 128 项十六进制表 + permutex2var
 *        一次得到两个半字节的值与合法性掩码；
 *      - 合法时把 '%' 车道替换成解码字节，再用 VPCOMPRESSB 把每个
 *        转义三元组压成 1 字节（删掉两个十六进制字符）；
 *      - 跨块边界的转义（'%' 落在块内 62/63 位）用 carry 掩码处理：
 *        其落在下一块开头的十六进制位在本块解码、在下一块压缩时抑制，
 *        因此每个 64B 块都走同一条完整向量路径，无需截断回退；
 *      - 每轮处理 128 输入字节，两块独立，便于 CPU 重叠执行；
 *        所有向量读都在显式长度边界内（双块最深读到 i+129）。
 *   3. 编译期/运行时不支持 AVX-512 时自动用标量。
 *
 * 严格语义：任何 '%' 后不是两个十六进制字符、或 '%' 不成对，立即返回
 * URD_INVALID；输出缓冲不足返回 URD_NOSPACE。输入全程 const，不修改。
 */
#include "p3_url_dec.h"

#include <string.h>
#include <stdlib.h>
#include <stdint.h>

#define URD_OK       0
#define URD_INVALID (-1)
#define URD_NOSPACE  (-2)

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
/* 标量路径的 256 项十六进制值表；-1 表示非十六进制。 */
static const int8_t URD_HEX[256] = {
    [0 ... 255] = -1,
    ['0'] = 0, ['1'] = 1, ['2'] = 2, ['3'] = 3, ['4'] = 4,
    ['5'] = 5, ['6'] = 6, ['7'] = 7, ['8'] = 8, ['9'] = 9,
    ['A'] = 10, ['B'] = 11, ['C'] = 12, ['D'] = 13, ['E'] = 14, ['F'] = 15,
    ['a'] = 10, ['b'] = 11, ['c'] = 12, ['d'] = 13, ['e'] = 14, ['f'] = 15,
};

/* 向量查表：ASCII 0..127 -> 半字节值；0x80 表示非十六进制。 */
static const unsigned char URD_TAB128[128] = {
    [0 ... 127] = 0x80,
    ['0'] = 0,  ['1'] = 1,  ['2'] = 2,  ['3'] = 3,  ['4'] = 4,
    ['5'] = 5,  ['6'] = 6,  ['7'] = 7,  ['8'] = 8,  ['9'] = 9,
    ['A'] = 10, ['B'] = 11, ['C'] = 12, ['D'] = 13, ['E'] = 14, ['F'] = 15,
    ['a'] = 10, ['b'] = 11, ['c'] = 12, ['d'] = 13, ['e'] = 14, ['f'] = 15,
};
#pragma GCC diagnostic pop

#if defined(__x86_64__) || defined(__i386__)
#include <immintrin.h>
#define URD_X86 1
#else
#define URD_X86 0
#endif

/*
 * 标量严格内核。
 * out==NULL：只校验/计数，不写；否则 out 至少有 limit 个 payload 字节
 * （调用方按 cap-1 传入），写出第 limit+1 个字节前返回 NOSPACE。
 * *k 为输出字节数（出错时为前缀长度）。
 */
static int urd_scalar(const unsigned char *in, size_t n, unsigned char *out,
                      size_t limit, size_t *k_out) {
    size_t i = 0, k = 0;
    while (i < n) {
        if (in[i] == '%') {
            if (i + 2 >= n) { *k_out = k; return URD_INVALID; }
            int h = URD_HEX[in[i + 1]];
            int l = URD_HEX[in[i + 2]];
            if (h < 0 || l < 0) { *k_out = k; return URD_INVALID; }
            if (out) {
                if (k >= limit) { *k_out = k; return URD_NOSPACE; }
                out[k++] = (unsigned char)((h << 4) | l);
            } else {
                k++;
            }
            i += 3;
        } else {
            size_t j = i + 1;
            while (j < n && in[j] != '%') j++;
            size_t run = j - i;
            if (out) {
                if (k + run > limit) {
                    size_t take = limit - k;
                    if (take) memcpy(out + k, in + i, take);
                    k += take;
                    *k_out = k;
                    return URD_NOSPACE;
                }
                memcpy(out + k, in + i, run);
                k += run;
            } else {
                k += run;
            }
            i = j;
        }
    }
    *k_out = k;
    return URD_OK;
}

#if URD_X86

#define URD_TGT512 \
    __attribute__((target("avx512f,avx512bw,avx512vl,avx512vbmi,avx512vbmi2")))

#define URD_TOP2 0xC000000000000000ULL

/* 块尾跨边界转义 -> 下一块开头需要抑制的车道掩码（bit0/bit1）。 */
static inline unsigned long long urd_carry_out(__mmask64 pm) {
    __mmask64 e = pm & URD_TOP2;
    if (!e) return 0;
    size_t t = (size_t)__builtin_ctzll((unsigned long long)e); /* 62 或 63 */
    return t == 62 ? 1ULL : 3ULL;   /* p=62 吃掉下一块 lane0；p=63 吃 lane0,1 */
}

/*
 * 处理一个 64B 块。
 *   a  块原始字节（in+i）；pm = '%' 掩码；
 *   b  = in+i+1 起的 64B 窗（高位十六进制位）；
 *   c  = in+i+2 起的 64B 窗（低位十六进制位）；
 *   carry_in 为上一块尾跨边界转义落在本块开头的十六进制位掩码；
 *   返回本块压缩后输出字节数；*carry_out 为本块尾跨边界转义给下一块的
 *   抑制掩码；非法转义返回 -1。out 非 NULL 时把压缩结果写到 out+*k。
 */
URD_TGT512
static int urd_block64(__m512i a, __mmask64 pm, __m512i b, __m512i c,
                       __m512i tab_lo, __m512i tab_hi, __m512i hi_mask,
                       unsigned long long carry_in,
                       unsigned long long *carry_out,
                       unsigned char *out, size_t limit, size_t *k) {
    __m512i nb = _mm512_permutex2var_epi8(tab_lo, b, tab_hi);
    __m512i nc = _mm512_permutex2var_epi8(tab_lo, c, tab_hi);
    __mmask64 vb = ~(_mm512_movepi8_mask(b) | _mm512_movepi8_mask(nb));
    __mmask64 vc = ~(_mm512_movepi8_mask(c) | _mm512_movepi8_mask(nc));
    if (pm & ~(vb & vc)) return URD_INVALID;

    __mmask64 raw_keep = (unsigned long long)(~((pm << 1) | (pm << 2)));
    __mmask64 keep = raw_keep & (~(__mmask64)carry_in);
    size_t cnt = (size_t)_mm_popcnt_u64((unsigned long long)keep);
    *carry_out = urd_carry_out(pm);

    if (out) {
        if (*k + cnt > limit) return URD_NOSPACE;
        __m512i dh = _mm512_and_si512(_mm512_slli_epi16(nb, 4), hi_mask);
        __m512i decv = _mm512_or_si512(dh, nc);
        __m512i res = _mm512_mask_blend_epi8(pm, a, decv);
        if (*k + 64 <= limit + 1) {
            _mm512_storeu_si512((void *)(out + *k),
                                 _mm512_maskz_compress_epi8(keep, res));
        } else {
            _mm512_mask_compressstoreu_epi8(out + *k, keep, res);
        }
    }
    *k += cnt;
    return URD_OK;
}

/*
 * AVX-512 双块内核。边界约定见文件头。语义与 urd_scalar 逐字节一致。
 */
URD_TGT512
static int urd_avx512(const unsigned char *in, size_t n, unsigned char *out,
                       size_t limit, size_t *k_out) {
    const __m512i tab_lo = _mm512_loadu_si512((const void *)URD_TAB128);
    const __m512i tab_hi = _mm512_loadu_si512((const void *)(URD_TAB128 + 64));
    const __m512i hi_mask = _mm512_set1_epi8((char)0xF0);
    const __m512i vpct = _mm512_set1_epi8('%');

    size_t i = 0, k = 0;
    unsigned long long carry = 0;   /* 上一块尾跨边界转义留给当前块的抑制 */

    /* 每轮 128 输入字节；块1 的 c 窗最深读到 i+129。 */
    while (i + 130 <= n) {
        __m512i a0 = _mm512_loadu_si512((const void *)(in + i));
        __m512i a1 = _mm512_loadu_si512((const void *)(in + i + 64));
        __mmask64 p0 = _mm512_cmpeq_epi8_mask(a0, vpct);
        __mmask64 p1 = _mm512_cmpeq_epi8_mask(a1, vpct);

        if (!(p0 | p1) && carry == 0) {
            /* 两块都无 '%' 且没有待抑制的跨块位：整块直写最快路径。 */
            if (out) {
                if (k + 128 > limit) { *k_out = k; return URD_NOSPACE; }
                _mm512_storeu_si512((void *)(out + k), a0);
                _mm512_storeu_si512((void *)(out + k + 64), a1);
            }
            k += 128;
            i += 128;
            carry = 0;
            continue;
        }

        __m512i b0 = _mm512_loadu_si512((const void *)(in + i + 1));
        __m512i c0 = _mm512_loadu_si512((const void *)(in + i + 2));
        __m512i b1 = _mm512_loadu_si512((const void *)(in + i + 65));
        __m512i c1 = _mm512_loadu_si512((const void *)(in + i + 66));

        unsigned long long mid = 0, next_carry = 0;
        int r;
        r = urd_block64(a0, p0, b0, c0, tab_lo, tab_hi, hi_mask,
                        carry, &mid, out, limit, &k);
        if (r != URD_OK) { *k_out = k; return r; }
        r = urd_block64(a1, p1, b1, c1, tab_lo, tab_hi, hi_mask,
                        mid, &next_carry, out, limit, &k);
        if (r != URD_OK) { *k_out = k; return r; }
        carry = next_carry;
        i += 128;
    }

    /* 剩余 66..129 字节：单块向量循环，carry 在块间传播。 */
    while (i + 66 <= n) {
        __m512i a = _mm512_loadu_si512((const void *)(in + i));
        __mmask64 pm = _mm512_cmpeq_epi8_mask(a, vpct);
        __m512i b = _mm512_loadu_si512((const void *)(in + i + 1));
        __m512i c = _mm512_loadu_si512((const void *)(in + i + 2));
        unsigned long long co = 0;
        int r = urd_block64(a, pm, b, c, tab_lo, tab_hi, hi_mask,
                            carry, &co, out, limit, &k);
        if (r != URD_OK) { *k_out = k; return r; }
        carry = co;
        i += 64;
    }

    /* 最后 <66 字节走标量；若最后一个向量块留下跨边界十六进制位，
     * 它们已被该块解码、这里跳过。carry 是车道抑制掩码（0/1/3），
     * 对应的跳过字节数是其置位位数（0/1/2），不能直接当字节数。 */
    size_t skip = (size_t)__builtin_popcountll((unsigned long long)carry);
    if (skip > n - i) skip = n - i;
    size_t kt = 0;
    int r = urd_scalar(in + i + skip, n - i - skip,
                       out ? out + k : NULL, out ? limit - k : 0, &kt);
    *k_out = k + kt;
    return r;
}

#endif /* URD_X86 */

typedef int (*urd_kernel_fn)(const unsigned char *, size_t, unsigned char *,
                             size_t, size_t *);

static urd_kernel_fn urd_kernel = urd_scalar;

#if URD_X86
__attribute__((constructor))
static void urd_init(void) {
    __builtin_cpu_init();
    if (__builtin_cpu_supports("avx512f") &&
        __builtin_cpu_supports("avx512bw") &&
        __builtin_cpu_supports("avx512vbmi") &&
        __builtin_cpu_supports("avx512vbmi2")) {
        urd_kernel = urd_avx512;
    }
}
#endif

static int urd_run(const char *s, size_t n, char *out, size_t cap, size_t *k) {
    size_t limit = (out && cap) ? cap - 1 : 0;
    int r = urd_kernel((const unsigned char *)s, n, (unsigned char *)out,
                       limit, k);
    if (r == URD_INVALID) return P3_URD_EINVAL;
    if (r == URD_NOSPACE) return P3_URD_ENOSPC;
    return P3_URD_OK;
}

/* ================= 公开 API ================= */

int p3_url_dec_decode(const char *s, size_t n, char *out, size_t cap,
                      size_t *out_len) {
    size_t k = 0;
    if (out_len) *out_len = 0;
    if (s == NULL && n != 0) return P3_URD_EINVAL;

    int r = urd_run(s, n, out, cap, &k);
    if (r == P3_URD_OK && out != NULL && cap > 0 && k < cap) {
        out[k] = '\0';
    }
    if (out_len) *out_len = k;
    return r;
}

size_t p3_url_dec_length(const char *s, size_t n) {
    size_t k = 0;
    if (s == NULL && n != 0) return P3_URL_DEC_ERR_INVALID;
    int r = p3_url_dec_decode(s, n, NULL, 0, &k);
    return r == P3_URD_OK ? k : P3_URL_DEC_ERR_INVALID;
}

int p3_url_dec_alloc(const char *s, size_t n, char **out, size_t *out_len) {
    if (out == NULL) return P3_URD_EINVAL;
    *out = NULL;
    if (out_len) *out_len = 0;
    if (s == NULL && n != 0) return P3_URD_EINVAL;

    size_t k = 0;
    int r = p3_url_dec_decode(s, n, NULL, 0, &k);
    if (r != P3_URD_OK) return r;

    char *buf = (char *)malloc(k + 1);
    if (buf == NULL) return P3_URD_EOM;

    size_t k2 = 0;
    r = p3_url_dec_decode(s, n, buf, k + 1, &k2);
    if (r != P3_URD_OK || k2 != k) {
        free(buf);
        return r == P3_URD_OK ? P3_URD_EINVAL : r;
    }
    buf[k] = '\0';
    *out = buf;
    if (out_len) *out_len = k;
    return P3_URD_OK;
}

void p3_url_dec_free(void *p) {
    free(p);
}

int p3_url_dec_decode_cstr(const char *s, char *out, size_t cap,
                           size_t *out_len) {
    return p3_url_dec_decode(s, s ? strlen(s) : 0, out, cap, out_len);
}

size_t p3_url_decode_strict_n(const char *s, size_t n, char *out, size_t cap) {
    size_t k = 0;
    int r = p3_url_dec_decode(s, n, out, cap, &k);
    if (r == P3_URD_OK) return k;
    if (r == P3_URD_ENOSPC) return P3_URL_DEC_ERR_NOSPACE;
    return P3_URL_DEC_ERR_INVALID;
}

size_t p3_url_decode_strict(const char *s, char *out, size_t cap) {
    return p3_url_decode_strict_n(s, s ? strlen(s) : 0, out, cap);
}
