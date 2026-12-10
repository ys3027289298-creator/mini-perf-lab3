/*
 * p3_escape_html —— 服务端渲染链路最后一步的高性能 HTML 转义。
 *
 * 四个特殊字符，映射与 p3_unescape_html 严格互逆：
 *   &  -> &amp;   (5)
 *   <  -> &lt;    (4)
 *   >  -> &gt;    (4)
 *   "  -> &quot;  (6)
 *
 * 设计要点（对应验收标准）：
 *   - 长度由调用方显式给出（_n 系列），函数体内没有 strlen 预扫；
 *   - 核心发射单遍完成：SSE2 一次载入并精确比较 16 个字节
 *     （x86-64 基线自带 cmpeq，对 UTF-8 多字节字节 >= 0x80 不会误命中），
 *     干净块直接把 16 字节向量写到输出；含特殊字符的块退化为块内
 *     标量查表发射实体，尾部不足 16 字节走标量；
 *   - 无特殊字符时输出与输入等长，绑定层/扩展据此原样返回原对象；
 *   - 内核零堆分配，只有寄存器/栈与一张 256 项实体表；
 *   - 纯 C11 标量回退保证非 x86 / 关闭 SSE2 时语义完全一致。
 */
#include "perf3.h"

#include <string.h>
#include <stdint.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

static inline int p3_is_special(unsigned char c) {
    return c == '&' || c == '<' || c == '>' || c == '"';
}

/* 实体描述：文本 + 长度（长度常量化，热路径不调 strlen）。 */
typedef struct {
    const char *text;
    size_t len;
} p3_ent_t;

static const p3_ent_t P3_ENT[256] = {
    ['&'] = { "&amp;",  5 },
    ['<'] = { "&lt;",   4 },
    ['>'] = { "&gt;",   4 },
    ['"'] = { "&quot;", 6 },
};

/*
 * 返回 s[0..n) 中第一个特殊字符的下标；一个都没有时返回 n。
 * 精确匹配：cmpeq 是逐字节相等比较，UTF-8 多字节序列（字节 >= 0x80）
 * 不会误命中四个 ASCII 特殊字符。
 */
static size_t p3_first_special(const unsigned char *s, size_t n) {
#if defined(__SSE2__)
    const __m128i va = _mm_set1_epi8((char)'&');
    const __m128i vl = _mm_set1_epi8((char)'<');
    const __m128i vg = _mm_set1_epi8((char)'>');
    const __m128i vq = _mm_set1_epi8((char)'"');
    size_t i = 0;
    while (i + 16 <= n) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(s + i));
        __m128i m = _mm_or_si128(
            _mm_or_si128(_mm_cmpeq_epi8(x, va), _mm_cmpeq_epi8(x, vl)),
            _mm_or_si128(_mm_cmpeq_epi8(x, vg), _mm_cmpeq_epi8(x, vq)));
        unsigned mask = (unsigned)_mm_movemask_epi8(m);
        if (mask != 0)
            return i + (size_t)__builtin_ctz(mask);
        i += 16;
    }
    for (; i < n; i++)
        if (p3_is_special(s[i]))
            return i;
    return n;
#else
    for (size_t i = 0; i < n; i++)
        if (p3_is_special(s[i]))
            return i;
    return n;
#endif
}

/* 是否含任一特殊字符（绑定层无特殊字符原样返回用）。 */
int p3_escape_html_has_n(const char *s, size_t n) {
    return p3_first_special((const unsigned char *)s, n) != n;
}

/*
 * 转义后的确切长度（不含 NUL）。
 * 每个特殊字符的净增量：& +4，< +3，> +3，" +5。
 */
size_t p3_escape_html_len_n(const char *s_, size_t n) {
    const unsigned char *s = (const unsigned char *)s_;
    size_t total = 0, amp = 0, quot = 0;
    size_t i = 0;
#if defined(__SSE2__)
    const __m128i va = _mm_set1_epi8((char)'&');
    const __m128i vq = _mm_set1_epi8((char)'"');
    const __m128i vl = _mm_set1_epi8((char)'<');
    const __m128i vg = _mm_set1_epi8((char)'>');
    while (i + 16 <= n) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(s + i));
        unsigned ma = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, va));
        unsigned mq = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, vq));
        unsigned ml = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, vl));
        unsigned mg = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, vg));
        total += (size_t)__builtin_popcount(ma | mq | ml | mg);
        amp   += (size_t)__builtin_popcount(ma);
        quot  += (size_t)__builtin_popcount(mq);
        i += 16;
    }
#endif
    for (; i < n; i++) {
        unsigned char c = s[i];
        if (p3_is_special(c)) {
            total++;
            if (c == '&') amp++;
            else if (c == '"') quot++;
        }
    }
    /* n + 3*total + 1*(每个&) + 2*(每个") */
    return n + 3 * total + amp + 2 * quot;
}

/*
 * 核心发射：单遍扫描 + 直接写输出。
 * 调用方保证 cap >= 转义长度 + 1（最坏情况 6*n+1 即可）。
 * 干净的 16 字节块一次 SIMD 比较、一次未对齐向量写；
 * 含特殊字符的块退化为块内标量查表（稀疏串里这类块占比很低）；
 * 尾部不足 16 字节走标量。返回写入字节数（不含 NUL）并写 NUL。
 */
size_t p3_escape_html_n(const char *s_, size_t n, char *out, size_t cap) {
    const unsigned char *s = (const unsigned char *)s_;
    size_t k = 0, i = 0;
    (void)cap; /* 契约：cap 足够；长度由 p3_escape_html_len_n 或 6n+1 上界保证 */

#if defined(__SSE2__)
    const __m128i va = _mm_set1_epi8((char)'&');
    const __m128i vl = _mm_set1_epi8((char)'<');
    const __m128i vg = _mm_set1_epi8((char)'>');
    const __m128i vq = _mm_set1_epi8((char)'"');
    while (i + 16 <= n) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(s + i));
        __m128i m = _mm_or_si128(
            _mm_or_si128(_mm_cmpeq_epi8(x, va), _mm_cmpeq_epi8(x, vl)),
            _mm_or_si128(_mm_cmpeq_epi8(x, vg), _mm_cmpeq_epi8(x, vq)));
        unsigned mask = (unsigned)_mm_movemask_epi8(m);
        if (mask == 0) {
            /* 整块都是普通字节：直接落到输出，输入/输出各只走一遍 */
            _mm_storeu_si128((__m128i *)(void *)(out + k), x);
            k += 16;
            i += 16;
        } else {
            for (int b = 0; b < 16; b++) {
                unsigned char c = s[i + (size_t)b];
                const p3_ent_t *e = P3_ENT + c;
                if (p3_is_special(c)) {
                    memcpy(out + k, e->text, e->len);
                    k += e->len;
                } else {
                    out[k++] = (char)c;
                }
            }
            i += 16;
        }
    }
#endif
    while (i < n) {
        unsigned char c = s[i];
        const p3_ent_t *e = P3_ENT + c;
        if (p3_is_special(c)) {
            memcpy(out + k, e->text, e->len);
            k += e->len;
        } else {
            out[k++] = (char)c;
        }
        i++;
    }
    out[k] = '\0';
    return k;
}

/* cap 不足时的安全标量路径：按仓库既有约定截断并 NUL 结尾。 */
static size_t p3_escape_bounded(const unsigned char *s, size_t n,
                                char *out, size_t cap) {
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = s[i];
        const p3_ent_t *e = p3_is_special(c) ? &P3_ENT[c] : 0;
        if (e) {
            for (size_t r = 0; r < e->len && k + 1 < cap; r++)
                out[k++] = e->text[r];
        } else if (k + 1 < cap) {
            out[k++] = (char)c;
        }
    }
    if (cap)
        out[k < cap ? k : cap - 1] = '\0';
    return k;
}

/* 既有 NUL 结尾 ABI：语义与旧实现一致（cap 不足则截断），
   容量足够时走 SIMD 快路径。 */
size_t p3_escape_html(const char *s, char *out, size_t cap) {
    size_t n = p3_strlen(s);
    if (cap == 0)
        return p3_escape_html_len_n(s, n);
    size_t need = p3_escape_html_len_n(s, n);
    if (need + 1 <= cap)
        return p3_escape_html_n(s, n, out, cap);
    return p3_escape_bounded((const unsigned char *)s, n, out, cap);
}
