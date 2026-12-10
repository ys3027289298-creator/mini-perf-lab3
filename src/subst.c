/*
 * p3_subst —— 字符置换快路径
 *
 * 三层实现，同一套逐字节语义：
 *   1. 标量：256 表查 / 26+26 字母表，任何平台都正确；
 *   2. AVX2：32 字节/轮，字母区间掩码 + nibble 双 pshufb 查 26 项表；
 *   3. AVX-512：64 字节/轮，同上（BW 掩码融合）；
 *      另有 AVX-512 VBMI 的 4×64 分块 VPERMB 通用 256 表内核。
 *
 * 运行时分派（__builtin_cpu_supports），可用环境变量 P3_SUBST_FORCE=
 * scalar|avx2|avx512 强制级别，便于测试与对照。全部内核零堆分配。
 */
#include "subst.h"

#include <immintrin.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- 映射构造 ---------------- */

void p3_subst_rot13_table(uint8_t table[256]) {
    for (int i = 0; i < 256; i++) table[i] = (uint8_t)i;
    for (int c = 'a'; c <= 'z'; c++)
        table[c] = (uint8_t)('a' + (c - 'a' + 13) % 26);
    for (int c = 'A'; c <= 'Z'; c++)
        table[c] = (uint8_t)('A' + (c - 'A' + 13) % 26);
}

void p3_subst_rot13_alphabet(uint8_t upper[26], uint8_t lower[26]) {
    for (int i = 0; i < 26; i++) {
        upper[i] = (uint8_t)('A' + (i + 13) % 26);
        lower[i] = (uint8_t)('a' + (i + 13) % 26);
    }
}

/* ---------------- 分派状态 ---------------- */

enum { LEVEL_SCALAR = 0, LEVEL_AVX2 = 2, LEVEL_AVX512 = 3 };

static int g_level = -1;
static int g_vbmi = 0;

static void init_dispatch(void) {
    if (g_level >= 0) return;
    __builtin_cpu_init();
    int level = LEVEL_SCALAR;
    if (__builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw"))
        level = LEVEL_AVX512;
    else if (__builtin_cpu_supports("avx2"))
        level = LEVEL_AVX2;
    g_vbmi = __builtin_cpu_supports("avx512f") &&
             __builtin_cpu_supports("avx512bw") &&
             __builtin_cpu_supports("avx512vbmi");

    const char *force = getenv("P3_SUBST_FORCE");
    if (force) {
        if (strcmp(force, "scalar") == 0) level = LEVEL_SCALAR;
        else if (strcmp(force, "avx2") == 0) level = LEVEL_AVX2;
        else if (strcmp(force, "avx512") == 0) level = LEVEL_AVX512;
    }
    g_level = level;
}

int p3_subst_level(void) {
    init_dispatch();
    return g_level;
}

const char *p3_subst_level_name(void) {
    init_dispatch();
    switch (g_level) {
        case LEVEL_AVX512: return "avx512";
        case LEVEL_AVX2:   return "avx2";
        default:           return "scalar";
    }
}

int p3_subst_vbmi(void) {
    init_dispatch();
    return g_vbmi;
}

/* ---------------- 标量内核 ---------------- */

static void table_scalar(const uint8_t *in, uint8_t *out, size_t n,
                         const uint8_t table[256]) {
    for (size_t i = 0; i < n; i++) out[i] = table[in[i]];
}

static void letters_scalar(const uint8_t *in, uint8_t *out, size_t n,
                           const uint8_t upper[26], const uint8_t lower[26]) {
    for (size_t i = 0; i < n; i++) {
        uint8_t c = in[i];
        if (c >= 'a' && c <= 'z') out[i] = lower[c - 'a'];
        else if (c >= 'A' && c <= 'Z') out[i] = upper[c - 'A'];
        else out[i] = c;
    }
}

/* ---------------- AVX2 字母表内核（32 字节/轮） ----------------
 * 26 项表拆成 16 + 10：j<16 用 t0 直查；j∈[16,25] 时低 nibble
 * 恰好是 0..9，用 t1（前 10 项放 lo[16..25]）查，再按 j>15 融合。
 * pshufb 按 128-bit lane 各用一份 16 字节表，故用 broadcast。 */
__attribute__((target("avx2")))
static void letters_avx2(const uint8_t *in, uint8_t *out, size_t n,
                         const uint8_t upper[26], const uint8_t lower[26]) {
    uint8_t lo0[16] = {0}, lo1[16] = {0}, up0[16] = {0}, up1[16] = {0};
    memcpy(lo0, lower, 16);
    memcpy(up0, upper, 16);
    for (int k = 0; k < 10; k++) { lo1[k] = lower[16 + k]; up1[k] = upper[16 + k]; }

    __m256i t_lo0 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)lo0));
    __m256i t_lo1 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)lo1));
    __m256i t_up0 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)up0));
    __m256i t_up1 = _mm256_broadcastsi128_si256(_mm_loadu_si128((const __m128i *)up1));
    const __m256i va = _mm256_set1_epi8('a');
    const __m256i vA = _mm256_set1_epi8('A');
    const __m256i v15 = _mm256_set1_epi8(15);
    const __m256i lo_lo = _mm256_set1_epi8('a' - 1);   /* x > '`' 即 x>='a' */
    const __m256i lo_hi = _mm256_set1_epi8('z' + 1);   /* '{' */
    const __m256i up_lo = _mm256_set1_epi8('A' - 1);
    const __m256i up_hi = _mm256_set1_epi8('Z' + 1);

    size_t i = 0;
    for (; i + 32 <= n; i += 32) {
        __m256i x = _mm256_loadu_si256((const __m256i *)(in + i));

        __m256i is_lo = _mm256_and_si256(_mm256_cmpgt_epi8(x, lo_lo),
                                         _mm256_cmpgt_epi8(lo_hi, x));
        __m256i is_up = _mm256_and_si256(_mm256_cmpgt_epi8(x, up_lo),
                                         _mm256_cmpgt_epi8(up_hi, x));

        __m256i jlo = _mm256_sub_epi8(x, va);
        __m256i jup = _mm256_sub_epi8(x, vA);

        __m256i rlo = _mm256_blendv_epi8(
            _mm256_shuffle_epi8(t_lo0, jlo),
            _mm256_shuffle_epi8(t_lo1, jlo),
            _mm256_cmpgt_epi8(jlo, v15));
        __m256i rup = _mm256_blendv_epi8(
            _mm256_shuffle_epi8(t_up0, jup),
            _mm256_shuffle_epi8(t_up1, jup),
            _mm256_cmpgt_epi8(jup, v15));

        __m256i y = _mm256_blendv_epi8(x, rlo, is_lo);
        y = _mm256_blendv_epi8(y, rup, is_up);
        _mm256_storeu_si256((__m256i *)(out + i), y);
    }
    for (; i < n; i++) {
        uint8_t c = in[i];
        if (c >= 'a' && c <= 'z') out[i] = lower[c - 'a'];
        else if (c >= 'A' && c <= 'Z') out[i] = upper[c - 'A'];
        else out[i] = c;
    }
}

/* ---------------- AVX-512 字母表内核（64 字节/轮） ---------------- */

__attribute__((target("avx512f,avx512bw")))
static void letters_avx512(const uint8_t *in, uint8_t *out, size_t n,
                           const uint8_t upper[26], const uint8_t lower[26]) {
    uint8_t lo0[16] = {0}, lo1[16] = {0}, up0[16] = {0}, up1[16] = {0};
    memcpy(lo0, lower, 16);
    memcpy(up0, upper, 16);
    for (int k = 0; k < 10; k++) { lo1[k] = lower[16 + k]; up1[k] = upper[16 + k]; }

    /* VPSHUFB zmm 仍按 128-bit lane 各取表的低 16 字节，把 16 字节表复制 4 份 */
    uint8_t tlo0[64] __attribute__((aligned(64)));
    uint8_t tlo1[64] __attribute__((aligned(64)));
    uint8_t tup0[64] __attribute__((aligned(64)));
    uint8_t tup1[64] __attribute__((aligned(64)));
    for (int lane = 0; lane < 4; lane++) {
        memcpy(tlo0 + lane * 16, lo0, 16);
        memcpy(tlo1 + lane * 16, lo1, 16);
        memcpy(tup0 + lane * 16, up0, 16);
        memcpy(tup1 + lane * 16, up1, 16);
    }
    __m512i t_lo0 = _mm512_load_si512(tlo0);
    __m512i t_lo1 = _mm512_load_si512(tlo1);
    __m512i t_up0 = _mm512_load_si512(tup0);
    __m512i t_up1 = _mm512_load_si512(tup1);

    const __m512i va = _mm512_set1_epi8('a');
    const __m512i vA = _mm512_set1_epi8('A');
    const __m512i v15 = _mm512_set1_epi8(15);
    const __m512i lo_lo = _mm512_set1_epi8('a' - 1);
    const __m512i lo_hi = _mm512_set1_epi8('z' + 1);
    const __m512i up_lo = _mm512_set1_epi8('A' - 1);
    const __m512i up_hi = _mm512_set1_epi8('Z' + 1);

    size_t i = 0;
    for (; i + 64 <= n; i += 64) {
        __m512i x = _mm512_loadu_si512((const void *)(in + i));

        __mmask64 is_lo = _mm512_cmp_epi8_mask(x, lo_lo, _MM_CMPINT_GT);
        is_lo &= _mm512_cmp_epi8_mask(lo_hi, x, _MM_CMPINT_GT);
        __mmask64 is_up = _mm512_cmp_epi8_mask(x, up_lo, _MM_CMPINT_GT);
        is_up &= _mm512_cmp_epi8_mask(up_hi, x, _MM_CMPINT_GT);

        __m512i jlo = _mm512_sub_epi8(x, va);
        __m512i jup = _mm512_sub_epi8(x, vA);

        __mmask64 hlo = _mm512_cmp_epi8_mask(jlo, v15, _MM_CMPINT_GT);
        __mmask64 hup = _mm512_cmp_epi8_mask(jup, v15, _MM_CMPINT_GT);
        __m512i rlo = _mm512_mask_blend_epi8(hlo,
                        _mm512_shuffle_epi8(t_lo0, jlo),
                        _mm512_shuffle_epi8(t_lo1, jlo));
        __m512i rup = _mm512_mask_blend_epi8(hup,
                        _mm512_shuffle_epi8(t_up0, jup),
                        _mm512_shuffle_epi8(t_up1, jup));

        __m512i y = _mm512_mask_blend_epi8(is_lo, x, rlo);
        y = _mm512_mask_blend_epi8(is_up, y, rup);
        _mm512_storeu_si512((void *)(out + i), y);
    }
    for (; i < n; i++) {
        uint8_t c = in[i];
        if (c >= 'a' && c <= 'z') out[i] = lower[c - 'a'];
        else if (c >= 'A' && c <= 'Z') out[i] = upper[c - 'A'];
        else out[i] = c;
    }
}

/* ---------------- AVX-512 VBMI 通用 256 表内核（64 字节/轮） ----------------
 * VPERMB 的语义是 table64[index & 63]：把 256 表切成 4 个 64 项块，
 * 每块做一次 permute，再按 index 高 2 位的无符号区间掩码融合。 */

__attribute__((target("avx512f,avx512bw,avx512vbmi")))
static void table256_avx512vbmi(const uint8_t *in, uint8_t *out, size_t n,
                                 const uint8_t table[256]) {
    __m512i t0 = _mm512_loadu_si512((const void *)(table + 0));
    __m512i t1 = _mm512_loadu_si512((const void *)(table + 64));
    __m512i t2 = _mm512_loadu_si512((const void *)(table + 128));
    __m512i t3 = _mm512_loadu_si512((const void *)(table + 192));
    const __m512i v64 = _mm512_set1_epi8(64);
    const __m512i v128 = _mm512_set1_epi8(128);
    const __m512i v192 = _mm512_set1_epi8(192);

    size_t i = 0;
    for (; i + 64 <= n; i += 64) {
        __m512i x = _mm512_loadu_si512((const void *)(in + i));
        __m512i r0 = _mm512_permutexvar_epi8(x, t0);
        __m512i r1 = _mm512_permutexvar_epi8(x, t1);
        __m512i r2 = _mm512_permutexvar_epi8(x, t2);
        __m512i r3 = _mm512_permutexvar_epi8(x, t3);

        __mmask64 lt64 = _mm512_cmp_epu8_mask(x, v64, _MM_CMPINT_LT);
        __mmask64 lt128 = _mm512_cmp_epu8_mask(x, v128, _MM_CMPINT_LT);
        __mmask64 lt192 = _mm512_cmp_epu8_mask(x, v192, _MM_CMPINT_LT);
        __mmask64 m1 = lt128 & ~lt64;      /* [64,128)  */
        __mmask64 m2 = lt192 & ~lt128;     /* [128,192) */
        __mmask64 m3 = ~lt192;             /* [192,256) */

        __m512i y = _mm512_mask_mov_epi8(r0, lt64, r0);
        y = _mm512_mask_blend_epi8(m1, y, r1);
        y = _mm512_mask_blend_epi8(m2, y, r2);
        y = _mm512_mask_blend_epi8(m3, y, r3);
        _mm512_storeu_si512((void *)(out + i), y);
    }
    for (; i < n; i++) out[i] = table[in[i]];
}

/* ---------------- 公共入口 ---------------- */

void p3_subst_letters(const uint8_t *in, uint8_t *out, size_t n,
                      const uint8_t upper[26], const uint8_t lower[26]) {
    init_dispatch();
    if (n == 0) return;
    switch (g_level) {
        case LEVEL_AVX512: letters_avx512(in, out, n, upper, lower); break;
        case LEVEL_AVX2:   letters_avx2(in, out, n, upper, lower);   break;
        default:           letters_scalar(in, out, n, upper, lower); break;
    }
}

void p3_subst_letters_inplace(uint8_t *buf, size_t n,
                              const uint8_t upper[26], const uint8_t lower[26]) {
    p3_subst_letters(buf, buf, n, upper, lower);
}

/* 判断 256 表是否“只有字母被改变”，若是则抽出 26+26 字母表走字母快路径 */
static int table_is_letter_only(const uint8_t table[256],
                                uint8_t upper[26], uint8_t lower[26]) {
    for (int b = 0; b < 256; b++) {
        int is_letter = (b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z');
        if (!is_letter && table[b] != (uint8_t)b) return 0;
    }
    for (int i = 0; i < 26; i++) {
        lower[i] = table['a' + i];
        upper[i] = table['A' + i];
    }
    return 1;
}

void p3_subst_apply(const uint8_t *in, uint8_t *out, size_t n,
                    const uint8_t table[256]) {
    init_dispatch();
    if (n == 0) return;

    uint8_t upper[26], lower[26];
    if (table_is_letter_only(table, upper, lower)) {
        p3_subst_letters(in, out, n, upper, lower);
        return;
    }
    /* 任意字节映射：优先 VBMI 256 表内核，否则标量 */
    if (g_level == LEVEL_AVX512 && g_vbmi)
        table256_avx512vbmi(in, out, n, table);
    else
        table_scalar(in, out, n, table);
}

void p3_subst_apply_inplace(uint8_t *buf, size_t n, const uint8_t table[256]) {
    p3_subst_apply(buf, buf, n, table);
}
