/*
 * p3_unescape_html —— 前端上报串的 HTML 实体还原（本任务的产品内核）。
 *
 * 题面口径：五个实体各自还原成原字符
 *   &amp;  -> &   (实体 5 字节)
 *   &lt;   -> <   (4)
 *   &gt;   -> >   (4)
 *   &quot; -> "   (6)
 *   &#39;  -> '   (5，前端上报里最常见的撇号写法)
 *
 * 另接受同一原字符的常见等价写法（不改变五实体契约，只是让还原更稳）：
 *   &apos; -> ' ；&#x27;/&#X27; -> '
 *   以及五个字符的十进制/十六进制数字引用（&#38; &#60; &#62; &#34;
 *   &#x26; &#x3c; &#x3e; &#x22; 等）。
 * 任何无法识别的 &... 序列一律逐字节原样保留（与仓库旧
 * p3_unescape_html_legacy 的语义一致），且本解码器单遍扫描、不递归：
 * 例如 &amp;lt; 只还原一层得到 &lt;，不会二次解码。
 *
 * 性能 / 内存设计（对应题面 1us / 300us / 15x / 峰值 <=1.2x 输出）：
 *   - 长度由调用方显式给出（_n 系列），函数体内没有 strlen 预扫；
 *   - 扫描用 SSE2 一次比较 16 字节里的 '&'（x86-64 基线自带；
 *     UTF-8 多字节字节 >= 0x80 不会误命中 ASCII '&'）；
 *     不含 '&' 的干净 16 字节块直接向量拷贝到输出（压缩式发射，
 *     输入每字节至多产出 1 字节，故输出不会比输入长）；
 *     命中 '&' 后退化到标量实体匹配（实体只在 '&' 处开始，
 *     跨 16 字节块边界也按全局长度 n 正确判定）；
 *   - 内核零堆分配，只有寄存器/栈；输出缓冲由调用方持有；
 *   - 纯 C11 标量回退保证非 x86 / 无 SSE2 时语义完全一致。
 */
#include "perf3.h"

#include <string.h>
#include <stdint.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif

/* 实体匹配结果：命中返回原字符（0 表示未命中，而任何目标字符都非 NUL），
 * *plen 写入该实体在输入中占据的字节数（含分号）。
 * 调用方保证 s[i] == '&' 且 i < n；所有比较都先做剩余长度检查。 */
static inline unsigned char
p3_match_entity(const unsigned char *s, size_t n, size_t i, size_t *plen)
{
    size_t rem = n - i;

    /* ---- 题面五个实体（前端上报的标准写法）---- */
    if (rem >= 5 && memcmp(s + i, "&amp;", 5) == 0) { *plen = 5; return '&'; }
    if (rem >= 4 && memcmp(s + i, "&lt;", 4) == 0)  { *plen = 4; return '<'; }
    if (rem >= 4 && memcmp(s + i, "&gt;", 4) == 0)  { *plen = 4; return '>'; }
    if (rem >= 6 && memcmp(s + i, "&quot;", 6) == 0) { *plen = 6; return '"'; }
    if (rem >= 5 && memcmp(s + i, "&#39;", 5) == 0) { *plen = 5; return '\''; }

    /* ---- 第五个字符（撇号）的等价实体写法 ---- */
    if (rem >= 6 && memcmp(s + i, "&apos;", 6) == 0) { *plen = 6; return '\''; }
    if (rem >= 6 &&
        (memcmp(s + i, "&#x27;", 6) == 0 || memcmp(s + i, "&#X27;", 6) == 0)) {
        *plen = 6; return '\'';
    }

    /* ---- 其余四个字符的数字引用等价写法（HTML 合法，容错用）---- */
    if (rem >= 5 && memcmp(s + i, "&#38;", 5) == 0) { *plen = 5; return '&'; }
    if (rem >= 5 && memcmp(s + i, "&#60;", 5) == 0) { *plen = 5; return '<'; }
    if (rem >= 5 && memcmp(s + i, "&#62;", 5) == 0) { *plen = 5; return '>'; }
    if (rem >= 5 && memcmp(s + i, "&#34;", 5) == 0) { *plen = 5; return '"'; }
    if (rem >= 6 &&
        (memcmp(s + i, "&#x26;", 6) == 0 || memcmp(s + i, "&#X26;", 6) == 0)) {
        *plen = 6; return '&';
    }
    if (rem >= 6 &&
        (memcmp(s + i, "&#x3c;", 6) == 0 || memcmp(s + i, "&#X3C;", 6) == 0)) {
        *plen = 6; return '<';
    }
    if (rem >= 6 &&
        (memcmp(s + i, "&#x3e;", 6) == 0 || memcmp(s + i, "&#X3E;", 6) == 0)) {
        *plen = 6; return '>';
    }
    if (rem >= 6 &&
        (memcmp(s + i, "&#x22;", 6) == 0 || memcmp(s + i, "&#X22;", 6) == 0)) {
        *plen = 6; return '"';
    }

    return 0;
}

/*
 * 还原后的确切字节长度（不含 NUL）。
 * 每个被识别的实体由 L 字节压缩成 1 字节，净省 L-1；其余字节 1:1。
 * 用 SSE2 定位块内第一个 '&'，普通块整块跳过；只在 '&' 处做匹配。
 */
size_t p3_unescape_html_len_n(const char *s_, size_t n)
{
    const unsigned char *s = (const unsigned char *)s_;
    size_t savings = 0;
    size_t i = 0;

#if defined(__SSE2__)
    const __m128i va = _mm_set1_epi8((char)'&');
    while (i + 16 <= n) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(s + i));
        unsigned mask = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, va));
        if (mask == 0) {
            i += 16;
            continue;
        }
        i += (size_t)__builtin_ctz(mask);
        /* 落到 s[i]=='&' 的标量处理（可能一次跨过当前 16 字节块） */
        for (;;) {
            if (i >= n) break;
            size_t elen = 0;
            unsigned char ch = p3_match_entity(s, n, i, &elen);
            if (ch) { savings += elen - 1; i += elen; }
            else { i += 1; }
            /* 若已进入一个全新的 16 字节块，交回 SIMD 扫描 */
            if (i + 16 <= n) break;
        }
    }
#endif
    while (i < n) {
        if (s[i] != '&') { i++; continue; }
        size_t elen = 0;
        unsigned char ch = p3_match_entity(s, n, i, &elen);
        if (ch) { savings += elen - 1; i += elen; }
        else { i++; }
    }
    return n - savings;
}

/* 是否含任一可识别实体（等价于还原长度 < 输入长度）。 */
int p3_unescape_html_has_n(const char *s, size_t n)
{
    return p3_unescape_html_len_n(s, n) < n;
}

/*
 * 核心发射：单遍扫描 + 压缩写入。
 * 调用方保证 cap >= p3_unescape_html_len_n(s,n) + 1（上界 n+1 即可，
 * 因为还原不会变长）。返回写入字节数（不含 NUL）并写 NUL。
 */
size_t p3_unescape_html_n(const char *s_, size_t n, char *out, size_t cap)
{
    const unsigned char *s = (const unsigned char *)s_;
    size_t i = 0, k = 0;
    (void)cap; /* 契约：cap 足够；长度由 p3_unescape_html_len_n 或 n+1 上界保证 */

#if defined(__SSE2__)
    const __m128i va = _mm_set1_epi8((char)'&');
    while (i + 16 <= n) {
        __m128i x = _mm_loadu_si128((const __m128i *)(const void *)(s + i));
        unsigned mask = (unsigned)_mm_movemask_epi8(_mm_cmpeq_epi8(x, va));
        if (mask == 0) {
            /* 整块无 '&'：16 字节全部 1:1 透传，向量直写输出 */
            _mm_storeu_si128((__m128i *)(void *)(out + k), x);
            k += 16;
            i += 16;
            continue;
        }
        unsigned b = (unsigned)__builtin_ctz(mask);
        if (b) {
            /* 第一个 '&' 之前的 b 个干净字节 */
            memcpy(out + k, s + i, b);
            k += b;
            i += b;
        }
        /* 此刻 s[i] == '&'：标量还原（实体可跨块边界） */
        size_t elen = 0;
        unsigned char ch = p3_match_entity(s, n, i, &elen);
        if (ch) {
            out[k++] = (char)ch;
            i += elen;
        } else {
            out[k++] = '&';
            i++;
        }
    }
#endif
    while (i < n) {
        if (s[i] != '&') {
            out[k++] = (char)s[i++];
            continue;
        }
        size_t elen = 0;
        unsigned char ch = p3_match_entity(s, n, i, &elen);
        if (ch) {
            out[k++] = (char)ch;
            i += elen;
        } else {
            out[k++] = '&';
            i++;
        }
    }
    out[k] = '\0';
    return k;
}

/* cap 不足时的安全标量路径：按仓库既有约定截断并始终 NUL 结尾。 */
static size_t p3_unescape_bounded(const unsigned char *s, size_t n,
                                   char *out, size_t cap)
{
    size_t i = 0, k = 0;
    while (i < n && k + 1 < cap) {
        if (s[i] != '&') { out[k++] = (char)s[i++]; continue; }
        size_t elen = 0;
        unsigned char ch = p3_match_entity(s, n, i, &elen);
        if (ch) {
            if (k + 1 >= cap) break;
            out[k++] = (char)ch;
            i += elen;
        } else {
            out[k++] = '&';
            i++;
        }
    }
    if (cap) out[k < cap ? k : cap - 1] = '\0';
    return k;
}

/*
 * 既有 NUL 结尾 ABI（include/perf3.h 声明）：
 *   cap == 0            只探测并返回所需长度；
 *   cap 足够            走 SIMD 快路径（内部先求确切长度）；
 *   cap 不足            安全截断路径。
 * 语义为五实体（+等价写法）还原，旧的四实体朴素实现保留为
 * p3_unescape_html_legacy（src/perf3.c）供 A/B 对照。
 */
size_t p3_unescape_html(const char *s, char *out, size_t cap)
{
    size_t n = p3_strlen(s);
    size_t need = p3_unescape_html_len_n(s, n);
    if (cap == 0)
        return need;
    if (need + 1 <= cap)
        return p3_unescape_html_n(s, n, out, cap);
    return p3_unescape_bounded((const unsigned char *)s, n, out, cap);
}
