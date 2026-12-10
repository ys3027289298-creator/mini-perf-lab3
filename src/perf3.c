#include "perf3.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>
#include <stdio.h>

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
