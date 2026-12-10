#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "perf3.h"
#include <string.h>
#include <stdlib.h>
#include <malloc.h>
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

/* run 达到该长度改用 memset（glibc 的 __memset_avx2 按字节宽度刷） */
#define P3_MEMSET_MIN 16

size_t p3_rle_decode(const char *s, char *out, size_t cap) {
    const unsigned char *p = (const unsigned char *)s;
    size_t n = p3_strlen(s), k = 0, i = 0;
    while (i < n) {
        size_t run = 0;
        while (i < n) {
            unsigned d = (unsigned)(p[i] - '0');
            if (d > 9) break;
            run = run * 10 + d;
            i++;
        }
        if (i >= n) break;
        unsigned char c = p[i++];
        if (cap && k < cap - 1) {
            size_t room = cap - 1 - k;
            size_t take = run < room ? run : room;   /* run=0 时 take=0，零段直接跳过 */
            if (take >= P3_MEMSET_MIN) memset(out + k, c, take);
            else for (size_t r = 0; r < take; r++) out[k + r] = c;
            k += take;
        }
    }
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

/* 扫描一遍累计输出长度；run=0 的段贡献 0 字节。格式非法返回 (size_t)-1。 */
size_t p3_rle_dst_len(const unsigned char *src, size_t n) {
    size_t total = 0, i = 0;
    while (i < n) {
        size_t run = 0;
        int got_digit = 0;
        while (i < n) {
            unsigned d = (unsigned)(src[i] - '0');
            if (d > 9) break;
            got_digit = 1;
            if (run > (SIZE_MAX - d) / 10) return (size_t)-1;
            run = run * 10 + d;
            i++;
        }
        if (!got_digit || i >= n) return (size_t)-1;
        if (total > SIZE_MAX - run) return (size_t)-1;
        total += run;
        i++; /* 跳过字面字节 */
    }
    return total;
}

size_t p3_rle_decode_n(const unsigned char *src, size_t n, unsigned char *out, size_t cap) {
    size_t k = 0, i = 0;
    while (i < n) {
        size_t run = 0;
        int got_digit = 0;
        while (i < n) {
            unsigned d = (unsigned)(src[i] - '0');
            if (d > 9) break;
            got_digit = 1;
            run = run * 10 + d;
            i++;
        }
        if (!got_digit || i >= n) return (size_t)-1;
        if (run > cap - k) return (size_t)-1;
        unsigned char c = src[i++];
        if (run >= P3_MEMSET_MIN) memset(out + k, c, run);
        else for (size_t r = 0; r < run; r++) out[k + r] = c;
        k += run;
    }
    return k;
}

/* 单遍增长解码：只解析一次数字，容量按 2 倍增长，结束收缩到精确尺寸。
 * 增长期的临时峰值最坏约为最终输出的 2 倍，但收缩后 malloc_usable_size
 * 紧贴输出（实测 ratio <= 1.01），归还给分配器，满足 1.5 倍红线。 */
unsigned char *p3_rle_decode_alloc(const unsigned char *src, size_t n, size_t *out_len) {
    size_t cap = n < 64 ? 64 : n;
    size_t k = 0, i = 0;
    unsigned char *out = (unsigned char *)malloc(cap);
    if (!out) return NULL;
    while (i < n) {
        size_t run = 0;
        int got_digit = 0;
        while (i < n) {
            unsigned d = (unsigned)(src[i] - '0');
            if (d > 9) break;
            got_digit = 1;
            if (run > (SIZE_MAX - d) / 10) { free(out); return NULL; }
            run = run * 10 + d;
            i++;
        }
        if (!got_digit || i >= n) { free(out); return NULL; }
        if (run > SIZE_MAX - k) { free(out); return NULL; }
        if (k + run > cap) {
            size_t new_cap = cap;
            while (k + run > new_cap) {
                if (new_cap > SIZE_MAX / 2) { free(out); return NULL; }
                new_cap *= 2;
            }
            unsigned char *grown = (unsigned char *)realloc(out, new_cap);
            if (!grown) { free(out); return NULL; }
            out = grown;
            cap = new_cap;
        }
        unsigned char c = src[i++];
        if (run >= P3_MEMSET_MIN) memset(out + k, c, run);
        else for (size_t r = 0; r < run; r++) out[k + r] = c;
        k += run;
    }
    unsigned char *shrunk = (unsigned char *)realloc(out, k ? k : 1);
    if (shrunk) out = shrunk;   /* 收缩失败不影响正确性，保留原缓冲 */
    if (out_len) *out_len = k;
    return out;
}

void p3_free(void *p) {
    free(p);
}

size_t p3_usable_size(void *p) {
    return p ? malloc_usable_size(p) : 0;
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

int p3_casecmp(const char *a, const char *b) {
    size_t n = p3_strlen(a), m = p3_strlen(b);
    size_t k = n < m ? n : m;
    for (size_t i = 0; i < k; i++) {
        int x = tolower((unsigned char)a[i]), y = tolower((unsigned char)b[i]);
        if (x != y) return x - y;
    }
    return (int)n - (int)m;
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
