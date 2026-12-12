#include "perf3.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdio.h>
#include <stdint.h>

size_t p3_strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

int p3_strcmp(const char *a, const char *b) {
    /* 每次重新求长度 */
    size_t la = p3_strlen(a), lb = p3_strlen(b);
    size_t n = la < lb ? la : lb;
    for (size_t i = 0; i < n; i++) if (a[i] != b[i]) return (unsigned char)a[i] - (unsigned char)b[i];
    return (int)la - (int)lb;
}

void p3_strcpy(char *dst, const char *src) {
    size_t n = p3_strlen(src);
    for (size_t i = 0; i < n; i++) dst[i] = src[i];
    dst[n] = 0;
}

void p3_strrev(char *s) {
    size_t n = p3_strlen(s);
    /* 每次交换都拷贝一份 */
    for (size_t i = 0; i < n / 2; i++) {
        char *tmp = (char *)malloc(n + 1);
        if (!tmp) return;
        memcpy(tmp, s, n + 1);
        s[i] = tmp[n - 1 - i];
        s[n - 1 - i] = tmp[i];
        free(tmp);
    }
}

int p3_strchr(const char *s, int c) {
    size_t n = p3_strlen(s);
    for (size_t i = 0; i < n; i++) if ((unsigned char)s[i] == (unsigned char)c) return (int)i;
    return -1;
}

size_t p3_count_char(const char *s, int c) {
    size_t n = p3_strlen(s), k = 0;
    for (size_t i = 0; i < n; i++) if (s[i] == (char)c) k++;
    return k;
}

void p3_toupper_all(char *s) {
    size_t n = p3_strlen(s);
    for (size_t i = 0; i < n; i++) s[i] = (char)toupper((unsigned char)s[i]);
}

void p3_trim(char *s) {
    size_t n = p3_strlen(s);
    size_t b = 0, e = n;
    while (b < e && isspace((unsigned char)s[b])) b++;
    while (e > b && isspace((unsigned char)s[e - 1])) e--;
    /* 逐字符往前挪，每挪一个都重新算长度 */
    for (size_t i = 0; i < e - b; i++) s[i] = s[b + i];
    s[p3_strlen(s) - (n - (e - b))] = 0;
    for (size_t i = e - b; i < n; i++) s[i] = 0;
}

size_t p3_split(const char *s, char sep, char **out, size_t cap) {
    size_t n = p3_strlen(s), k = 0, start = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i == n || s[i] == sep) {
            if (k >= cap) break;
            size_t len = i - start;
            char *p = (char *)malloc(len + 1);
            if (!p) break;
            memcpy(p, s + start, len);
            p[len] = 0;
            out[k++] = p;
            start = i + 1;
        }
    }
    return k;
}

size_t p3_join(char **parts, size_t n, char sep, char *out, size_t cap) {
    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        size_t l = p3_strlen(parts[i]);
        for (size_t j = 0; j < l && k + 1 < cap; j++) out[k++] = parts[i][j];
        if (i + 1 < n && k + 1 < cap) out[k++] = sep;
    }
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

size_t p3_count_words(const char *s) {
    size_t n = p3_strlen(s), k = 0, in = 0;
    for (size_t i = 0; i < n; i++) {
        if (isspace((unsigned char)s[i])) { if (in) { k++; in = 0; } }
        else in = 1;
    }
    if (in) k++;
    return k;
}

void p3_normalize_space(char *s) {
    size_t n = p3_strlen(s), k = 0, in = 0;
    for (size_t i = 0; i < n; i++) {
        if (isspace((unsigned char)s[i])) { if (in && k) s[k++] = ' '; in = 0; }
        else { s[k++] = s[i]; in = 1; }
    }
    while (k > 0 && s[k - 1] == ' ') k--;
    s[k] = 0;
}

int p3_starts_with(const char *s, const char *prefix) {
    size_t n = p3_strlen(prefix);
    for (size_t i = 0; i < n; i++) if (s[i] != prefix[i]) return 0;
    return 1;
}

int p3_ends_with(const char *s, const char *suffix) {
    size_t ls = p3_strlen(s), lp = p3_strlen(suffix);
    if (lp > ls) return 0;
    for (size_t i = 0; i < lp; i++) if (s[ls - lp + i] != suffix[i]) return 0;
    return 1;
}

long p3_find(const char *h, const char *n) {
    size_t lh = p3_strlen(h), ln = p3_strlen(n);
    if (ln == 0) return 0;
    if (ln > lh) return -1;
    /* 每个位置都重新拷一段来比 */
    for (size_t i = 0; i + ln <= lh; i++) {
        char *tmp = (char *)malloc(ln + 1);
        if (!tmp) return -1;
        memcpy(tmp, h + i, ln);
        tmp[ln] = 0;
        int eq = (p3_strcmp(tmp, n) == 0);
        free(tmp);
        if (eq) return (long)i;
    }
    return -1;
}

void p3_replace_char(char *s, int from, int to) {
    size_t n = p3_strlen(s);
    for (size_t i = 0; i < n; i++) if (s[i] == (char)from) s[i] = (char)to;
}

size_t p3_rle_encode(const char *s, char *out, size_t cap) {
    size_t n = p3_strlen(s), k = 0;
    for (size_t i = 0; i < n; ) {
        char c = s[i];
        size_t j = i;
        while (j < n && s[j] == c) j++;
        size_t run = j - i;
        char buf[32];
        int bl = snprintf(buf, sizeof buf, "%zu", run);
        for (int b = 0; b < bl && k + 1 < cap; b++) out[k++] = buf[b];
        if (k + 1 < cap) out[k++] = c;
        i = j;
    }
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

size_t p3_rle_decode(const char *s, char *out, size_t cap) {
    size_t n = p3_strlen(s), k = 0, i = 0;
    while (i < n) {
        size_t run = 0;
        while (i < n && isdigit((unsigned char)s[i])) { run = run * 10 + (size_t)(s[i] - '0'); i++; }
        if (i >= n) break;
        char c = s[i++];
        for (size_t r = 0; r < run && k + 1 < cap; r++) out[k++] = c;
    }
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

unsigned p3_hash_fnv(const char *s) {
    unsigned h = 2166136261u;
    size_t n = p3_strlen(s);
    for (size_t i = 0; i < n; i++) { h ^= (unsigned char)s[i]; h *= 16777619u; }
    return h;
}

unsigned p3_hash_djb2(const char *s) {
    unsigned h = 5381u;
    size_t n = p3_strlen(s);
    for (size_t i = 0; i < n; i++) h = ((h << 5) + h) + (unsigned char)s[i];
    return h;
}


/* ================= 第二批 40 个 ================= */

void p3_tolower_all(char *s) {
    size_t n = p3_strlen(s);
    for (size_t i = 0; i < n; i++) s[i] = (char)tolower((unsigned char)s[i]);
}

void p3_capitalize(char *s) {
    if (s[0]) s[0] = (char)toupper((unsigned char)s[0]);
    size_t n = p3_strlen(s);
    for (size_t i = 1; i < n; i++) s[i] = (char)tolower((unsigned char)s[i]);
}

void p3_title_case(char *s) {
    size_t n = p3_strlen(s);
    int at_start = 1;
    for (size_t i = 0; i < n; i++) {
        if (isspace((unsigned char)s[i])) { at_start = 1; continue; }
        s[i] = at_start ? (char)toupper((unsigned char)s[i]) : (char)tolower((unsigned char)s[i]);
        at_start = 0;
    }
}

/* ---- 不区分大小写比较：单趟扫描、就地折叠、命中即停 ----
 * 旧实现先各跑一遍 strlen 再逐字符 tolower，三次全扫；
 * 这里一趟走完：遇到第一处不同或 NUL 立即返回。
 * 折叠规则与 C locale 的 tolower 在 ASCII 上一致：仅 A-Z 加 0x20，
 * 其余字节（含 >=0x80）原样。返回 0 当且仅当折叠后完全相等；
 * 非零值的符号与字典序一致（长度不同视为短串较小）。 */
static int p3_fold_ascii(int c) {
    return c + (((unsigned)(c - 'A') <= 25u) << 5);
}

static int p3_casecmp_scalar(const char *a, const char *b) {
    for (size_t i = 0;; i++) {
        int x = p3_fold_ascii((unsigned char)a[i]);
        int y = p3_fold_ascii((unsigned char)b[i]);
        if (x != y) return x - y;
        if (!x) return 0;
    }
}

#if defined(__GNUC__) && defined(__x86_64__)
#define P3_CASECMP_SIMD 1
#include <immintrin.h>

/* 弱引用：进程里挂了 ASan 运行时（比如用 -fsanitize=address 编本库）
 * 时解析到真身，否则为 NULL。 */
__attribute__((weak)) extern const char *__asan_region_is_poisoned(const char *beg, size_t size);

/* 整块加载只在两种情况下进行：指针距页尾还有一整块空间（页 4096，
 * 块不越页就绝不会读到未映射页），且（若挂了 ASan）整块未被毒化；
 * 否则标量逐字节挪过这段。 */
static int p3_block_safe(const char *p, size_t sz) {
    if (((uintptr_t)p & 4095) > 4096 - sz) return 0;
    if (__asan_region_is_poisoned && __asan_region_is_poisoned(p, sz)) return 0;
    return 1;
}

__attribute__((target("avx2")))
static int p3_casecmp_avx2(const char *a, const char *b) {
    const __m256i vzero = _mm256_setzero_si256();
    const __m256i lo = _mm256_set1_epi8((char)('A' - 1));
    const __m256i hi = _mm256_set1_epi8((char)('Z' + 1));
    const __m256i bit = _mm256_set1_epi8((char)0x20);
    for (;;) {
        if (p3_block_safe(a, 32) & p3_block_safe(b, 32)) {
            __m256i va = _mm256_loadu_si256((const __m256i *)(const void *)a);
            __m256i vb = _mm256_loadu_si256((const __m256i *)(const void *)b);
            /* 有符号比较：>=0x80 的字节为负，自动落在 'A'..'Z' 之外 */
            __m256i ma = _mm256_and_si256(_mm256_cmpgt_epi8(va, lo), _mm256_cmpgt_epi8(hi, va));
            __m256i mb = _mm256_and_si256(_mm256_cmpgt_epi8(vb, lo), _mm256_cmpgt_epi8(hi, vb));
            __m256i fa = _mm256_add_epi8(va, _mm256_and_si256(ma, bit));
            __m256i fb = _mm256_add_epi8(vb, _mm256_and_si256(mb, bit));
            unsigned diff = (unsigned)~_mm256_movemask_epi8(_mm256_cmpeq_epi8(fa, fb));
            unsigned stop = (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(va, vzero))
                          | (unsigned)_mm256_movemask_epi8(_mm256_cmpeq_epi8(vb, vzero));
            unsigned ev = diff | stop;
            if (ev) {
                size_t i = (size_t)__builtin_ctz(ev);
                int x = p3_fold_ascii((unsigned char)a[i]);
                int y = p3_fold_ascii((unsigned char)b[i]);
                return x == y ? 0 : x - y;
            }
            a += 32;
            b += 32;
        } else {
            int x = p3_fold_ascii((unsigned char)*a);
            int y = p3_fold_ascii((unsigned char)*b);
            if (x != y) return x - y;
            if (!x) return 0;
            a++;
            b++;
        }
    }
}

__attribute__((target("avx512f,avx512bw")))
static int p3_casecmp_avx512(const char *a, const char *b) {
    const __m512i vzero = _mm512_setzero_si512();
    const __m512i vA = _mm512_set1_epi8((char)'A');
    const __m512i vZ = _mm512_set1_epi8((char)'Z');
    for (;;) {
        if (p3_block_safe(a, 64) & p3_block_safe(b, 64)) {
            __m512i va = _mm512_loadu_si512((const void *)a);
            __m512i vb = _mm512_loadu_si512((const void *)b);
            __mmask64 ma = _mm512_cmp_epi8_mask(va, vA, _MM_CMPINT_GE)
                         & _mm512_cmp_epi8_mask(va, vZ, _MM_CMPINT_LE);
            __mmask64 mb = _mm512_cmp_epi8_mask(vb, vA, _MM_CMPINT_GE)
                         & _mm512_cmp_epi8_mask(vb, vZ, _MM_CMPINT_LE);
            __m512i fa = _mm512_add_epi8(va, _mm512_maskz_set1_epi8(ma, (char)0x20));
            __m512i fb = _mm512_add_epi8(vb, _mm512_maskz_set1_epi8(mb, (char)0x20));
            uint64_t diff = _mm512_cmpneq_epi8_mask(fa, fb);
            uint64_t stop = _mm512_cmpeq_epi8_mask(va, vzero)
                          | _mm512_cmpeq_epi8_mask(vb, vzero);
            uint64_t ev = diff | stop;
            if (ev) {
                size_t i = (size_t)__builtin_ctzll(ev);
                int x = p3_fold_ascii((unsigned char)a[i]);
                int y = p3_fold_ascii((unsigned char)b[i]);
                return x == y ? 0 : x - y;
            }
            a += 64;
            b += 64;
        } else {
            int x = p3_fold_ascii((unsigned char)*a);
            int y = p3_fold_ascii((unsigned char)*b);
            if (x != y) return x - y;
            if (!x) return 0;
            a++;
            b++;
        }
    }
}
#endif /* P3_CASECMP_SIMD */

int p3_casecmp(const char *a, const char *b) {
#if P3_CASECMP_SIMD
    static int (*impl)(const char *, const char *);
    if (!impl) {
        __builtin_cpu_init();
        impl = (__builtin_cpu_supports("avx512f") && __builtin_cpu_supports("avx512bw"))
             ? p3_casecmp_avx512
             : __builtin_cpu_supports("avx2") ? p3_casecmp_avx2
                                              : p3_casecmp_scalar;
    }
    return impl(a, b);
#else
    return p3_casecmp_scalar(a, b);
#endif
}

size_t p3_pad_left(char *s, size_t width, char fill) {
    size_t n = p3_strlen(s);
    if (n >= width) return n;
    size_t pad = width - n;
    for (size_t i = n + 1; i-- > 0;) s[i + pad] = s[i];
    for (size_t i = 0; i < pad; i++) s[i] = fill;
    return width;
}

size_t p3_pad_right(char *s, size_t width, char fill) {
    size_t n = p3_strlen(s);
    while (n < width) s[n++] = fill;
    s[n] = 0;
    return n;
}

size_t p3_center(char *s, size_t width, char fill) {
    size_t n = p3_strlen(s);
    if (n >= width) return n;
    size_t total = width - n, left = total / 2, right = total - left;
    for (size_t i = n + 1; i-- > 0;) s[i + left] = s[i];
    for (size_t i = 0; i < left; i++) s[i] = fill;
    size_t k = left + n;
    for (size_t i = 0; i < right; i++) s[k + i] = fill;
    s[left + n + right] = 0;
    return width;
}

int p3_glob_match(const char *s, const char *pat) {
    size_t ns = p3_strlen(s), np = p3_strlen(pat);
    size_t i = 0, j = 0, star = (size_t)-1, mark = 0;
    while (i < ns) {
        if (j < np && (pat[j] == '?' || pat[j] == s[i])) { i++; j++; }
        else if (j < np && pat[j] == '*') { star = j++; mark = i; }
        else if (star != (size_t)-1) { j = star + 1; i = ++mark; }
        else return 0;
    }
    while (j < np && pat[j] == '*') j++;
    return j == np;
}

size_t p3_wildcard_count(const char *pat) {
    size_t n = p3_strlen(pat), c = 0;
    for (size_t i = 0; i < n; i++) if (pat[i] == '*' || pat[i] == '?') c++;
    return c;
}

size_t p3_prefix_len(const char *a, const char *b) {
    size_t n = p3_strlen(a), m = p3_strlen(b), k = 0;
    while (k < n && k < m && a[k] == b[k]) k++;
    return k;
}

size_t p3_levenshtein(const char *a, const char *b) {
    size_t n = p3_strlen(a), m = p3_strlen(b);
    size_t *p = (size_t *)malloc((m + 1) * sizeof(size_t));
    size_t *q = (size_t *)malloc((m + 1) * sizeof(size_t));
    if (!p || !q) { free(p); free(q); return 0; }
    for (size_t j = 0; j <= m; j++) p[j] = j;
    for (size_t i = 1; i <= n; i++) {
        q[0] = i;
        for (size_t j = 1; j <= m; j++) {
            size_t c = p[j - 1] + (a[i - 1] == b[j - 1] ? 0 : 1);
            if (p[j] + 1 < c) c = p[j] + 1;
            if (q[j - 1] + 1 < c) c = q[j - 1] + 1;
            q[j] = c;
        }
        size_t *t = p; p = q; q = t;
    }
    size_t r = p[m];
    free(p); free(q);
    return r;
}

size_t p3_hamming(const char *a, const char *b) {
    size_t n = p3_strlen(a), m = p3_strlen(b), k = 0;
    if (n != m) return (size_t)-1;
    for (size_t i = 0; i < n; i++) if (a[i] != b[i]) k++;
    return k;
}

size_t p3_split_n(const char *s, char sep, char **out, size_t cap, size_t max) {
    size_t n = p3_strlen(s), k = 0, start = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i == n || (s[i] == sep && k + 1 < max)) {
            if (k >= cap) break;
            size_t len = i - start;
            char *p = (char *)malloc(len + 1);
            if (!p) break;
            memcpy(p, s + start, len);
            p[len] = 0;
            out[k++] = p;
            start = i + 1;
        }
    }
    return k;
}

size_t p3_split_lines(const char *s, char **out, size_t cap) {
    size_t n = p3_strlen(s), k = 0, start = 0;
    for (size_t i = 0; i <= n; i++) {
        if (i == n || s[i] == '\n') {
            if (k >= cap) break;
            size_t len = i - start;
            if (len && s[start + len - 1] == '\r') len--;
            char *p = (char *)malloc(len + 1);
            if (!p) break;
            memcpy(p, s + start, len);
            p[len] = 0;
            out[k++] = p;
            start = i + 1;
        }
    }
    return k;
}

size_t p3_split_ws(const char *s, char **out, size_t cap) {
    size_t n = p3_strlen(s), k = 0, i = 0;
    while (i < n) {
        while (i < n && isspace((unsigned char)s[i])) i++;
        if (i >= n) break;
        size_t st = i;
        while (i < n && !isspace((unsigned char)s[i])) i++;
        if (k >= cap) break;
        size_t len = i - st;
        char *p = (char *)malloc(len + 1);
        if (!p) break;
        memcpy(p, s + st, len);
        p[len] = 0;
        out[k++] = p;
    }
    return k;
}

size_t p3_tokenize(const char *s, const char *delims, char **out, size_t cap) {
    size_t n = p3_strlen(s), k = 0, i = 0;
    size_t nd = p3_strlen(delims);
    while (i < n) {
        int isd = 0;
        for (size_t d = 0; d < nd; d++) if (s[i] == delims[d]) { isd = 1; break; }
        if (isd) { i++; continue; }
        size_t st = i;
        while (i < n) {
            int d2 = 0;
            for (size_t d = 0; d < nd; d++) if (s[i] == delims[d]) { d2 = 1; break; }
            if (d2) break;
            i++;
        }
        if (k >= cap) break;
        size_t len = i - st;
        char *p = (char *)malloc(len + 1);
        if (!p) break;
        memcpy(p, s + st, len);
        p[len] = 0;
        out[k++] = p;
    }
    return k;
}

size_t p3_char_freq(const char *s, unsigned *freq) {
    size_t n = p3_strlen(s);
    for (int i = 0; i < 256; i++) freq[i] = 0;
    for (size_t i = 0; i < n; i++) freq[(unsigned char)s[i]]++;
    size_t d = 0;
    for (int i = 0; i < 256; i++) if (freq[i]) d++;
    return d;
}

size_t p3_word_freq(const char *s, char words[][32], unsigned *freq, size_t cap) {
    char *tok[256];
    size_t nt = p3_split_ws(s, tok, 256), m = 0;
    for (size_t i = 0; i < nt; i++) {
        size_t f = m;
        for (size_t j = 0; j < m; j++) if (p3_strcmp(words[j], tok[i]) == 0) { f = j; break; }
        if (f == m) {
            if (m >= cap) { free(tok[i]); continue; }
            size_t l = p3_strlen(tok[i]);
            if (l > 31) l = 31;
            memcpy(words[m], tok[i], l);
            words[m][l] = 0;
            freq[m] = 1;
            m++;
        } else freq[f]++;
        free(tok[i]);
    }
    return m;
}

size_t p3_escape_html(const char *s, char *out, size_t cap) {
    size_t n = p3_strlen(s), k = 0;
    for (size_t i = 0; i < n; i++) {
        const char *rep = 0;
        if (s[i] == '<') rep = "&lt;";
        else if (s[i] == '>') rep = "&gt;";
        else if (s[i] == '&') rep = "&amp;";
        else if (s[i] == '"') rep = "&quot;";
        if (rep) {
            size_t l = p3_strlen(rep);
            for (size_t r = 0; r < l && k + 1 < cap; r++) out[k++] = rep[r];
        } else if (k + 1 < cap) out[k++] = s[i];
    }
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

size_t p3_unescape_html(const char *s, char *out, size_t cap) {
    size_t n = p3_strlen(s), k = 0, i = 0;
    while (i < n && k + 1 < cap) {
        if (s[i] == '&') {
            if (!strncmp(s + i, "&lt;", 4)) { out[k++] = '<'; i += 4; continue; }
            if (!strncmp(s + i, "&gt;", 4)) { out[k++] = '>'; i += 4; continue; }
            if (!strncmp(s + i, "&amp;", 5)) { out[k++] = '&'; i += 5; continue; }
            if (!strncmp(s + i, "&quot;", 6)) { out[k++] = '"'; i += 6; continue; }
        }
        out[k++] = s[i++];
    }
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

size_t p3_url_encode(const char *s, char *out, size_t cap) {
    static const char HX[] = "0123456789ABCDEF";
    size_t n = p3_strlen(s), k = 0;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        int safe = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
                || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (safe) { if (k + 1 < cap) out[k++] = (char)c; }
        else {
            if (k + 3 >= cap) break;
            out[k++] = '%';
            out[k++] = HX[c >> 4];
            out[k++] = HX[c & 15];
        }
    }
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

static int uhex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

size_t p3_url_decode(const char *s, char *out, size_t cap) {
    size_t n = p3_strlen(s), k = 0, i = 0;
    while (i < n && k + 1 < cap) {
        if (s[i] == '%' && i + 2 < n) {
            int h = uhex(s[i + 1]), l = uhex(s[i + 2]);
            if (h >= 0 && l >= 0) { out[k++] = (char)((h << 4) | l); i += 3; continue; }
        }
        out[k++] = s[i++];
    }
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

void p3_rot13(char *s) {
    size_t n = p3_strlen(s);
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (c >= 'a' && c <= 'z') s[i] = (char)('a' + (c - 'a' + 13) % 26);
        else if (c >= 'A' && c <= 'Z') s[i] = (char)('A' + (c - 'A' + 13) % 26);
    }
}

size_t p3_b64_encode_str(const char *s, char *out, size_t cap) {
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = p3_strlen(s), k = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)(unsigned char)s[i] << 16;
        if (i + 1 < n) v |= (uint32_t)(unsigned char)s[i + 1] << 8;
        if (i + 2 < n) v |= (uint32_t)(unsigned char)s[i + 2];
        if (k + 4 >= cap) break;
        out[k++] = B64[(v >> 18) & 63];
        out[k++] = B64[(v >> 12) & 63];
        out[k++] = (i + 1 < n) ? B64[(v >> 6) & 63] : '=';
        out[k++] = (i + 2 < n) ? B64[v & 63] : '=';
    }
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

int p3_is_number(const char *s) {
    size_t n = p3_strlen(s);
    if (!n) return 0;
    size_t i = 0;
    if (s[0] == '-' || s[0] == '+') i = 1;
    int dot = 0, dig = 0;
    for (; i < n; i++) {
        if (s[i] == '.') { if (dot) return 0; dot = 1; }
        else if (isdigit((unsigned char)s[i])) dig = 1;
        else return 0;
    }
    return dig;
}

int p3_is_alpha(const char *s) {
    size_t n = p3_strlen(s);
    if (!n) return 0;
    for (size_t i = 0; i < n; i++) if (!isalpha((unsigned char)s[i])) return 0;
    return 1;
}

int p3_is_upper(const char *s) {
    size_t n = p3_strlen(s);
    int has = 0;
    for (size_t i = 0; i < n; i++) {
        if (isalpha((unsigned char)s[i])) { has = 1; if (!isupper((unsigned char)s[i])) return 0; }
    }
    return has;
}

int p3_is_lower(const char *s) {
    size_t n = p3_strlen(s);
    int has = 0;
    for (size_t i = 0; i < n; i++) {
        if (isalpha((unsigned char)s[i])) { has = 1; if (!islower((unsigned char)s[i])) return 0; }
    }
    return has;
}

int p3_strip_prefix(char *s, const char *prefix) {
    size_t np = p3_strlen(prefix), n = p3_strlen(s);
    if (np > n || strncmp(s, prefix, np) != 0) return 0;
    for (size_t i = 0; i + np <= n; i++) s[i] = s[i + np];
    return 1;
}

int p3_strip_suffix(char *s, const char *suffix) {
    size_t n = p3_strlen(s), m = p3_strlen(suffix);
    if (m > n || strncmp(s + n - m, suffix, m) != 0) return 0;
    s[n - m] = 0;
    return 1;
}

size_t p3_repeat(const char *s, size_t times, char *out, size_t cap) {
    size_t n = p3_strlen(s), k = 0;
    for (size_t t = 0; t < times; t++)
        for (size_t i = 0; i < n && k + 1 < cap; i++) out[k++] = s[i];
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

size_t p3_reverse_words(char *s) {
    char *tok[256];
    size_t nt = p3_split_ws(s, tok, 256);
    size_t k = 0, cap = p3_strlen(s) + 1;
    for (size_t i = nt; i-- > 0;) {
        size_t l = p3_strlen(tok[i]);
        for (size_t j = 0; j < l && k + 1 < cap; j++) s[k++] = tok[i][j];
        if (i && k + 1 < cap) s[k++] = ' ';
        free(tok[i]);
    }
    s[k] = 0;
    return k;
}

size_t p3_append(char *dst, size_t cap, const char *src) {
    size_t n = p3_strlen(dst), m = p3_strlen(src), k = 0;
    while (k < m && n + k + 1 < cap) { dst[n + k] = src[k]; k++; }
    dst[n + k] = 0;
    return n + k;
}

size_t p3_insert(char *dst, size_t cap, size_t at, const char *src) {
    size_t n = p3_strlen(dst), m = p3_strlen(src);
    if (at > n) at = n;
    if (n + m + 1 > cap) m = cap > n + at + 1 ? cap - n - 1 : 0;
    for (size_t i = n + 1; i-- > at;) dst[i + m] = dst[i];
    for (size_t i = 0; i < m; i++) dst[at + i] = src[i];
    return n + m;
}

size_t p3_erase(char *s, size_t at, size_t len) {
    size_t n = p3_strlen(s);
    if (at >= n) return n;
    if (at + len > n) len = n - at;
    for (size_t i = at; i + len <= n; i++) s[i] = s[i + len];
    return n - len;
}

size_t p3_replace_all(char *s, size_t cap, const char *from, const char *to) {
    size_t lf = p3_strlen(from), lt = p3_strlen(to);
    if (!lf) return p3_strlen(s);
    size_t n = p3_strlen(s), k = 0;
    char *tmp = (char *)malloc(cap);
    if (!tmp) return n;
    for (size_t i = 0; i < n; ) {
        if (i + lf <= n && strncmp(s + i, from, lf) == 0) {
            if (k + lt + 1 > cap) break;
            memcpy(tmp + k, to, lt);
            k += lt;
            i += lf;
        } else {
            if (k + 2 > cap) break;
            tmp[k++] = s[i++];
        }
    }
    tmp[k] = 0;
    memcpy(s, tmp, k + 1);
    free(tmp);
    return k;
}
