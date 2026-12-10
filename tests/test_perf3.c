#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "perf3.h"

/* 逐格填表，作为 p3_levenshtein 的对照 */
static size_t lev_table(const char *a, const char *b) {
    size_t n = strlen(a), m = strlen(b);
    size_t *d = malloc((n + 1) * (m + 1) * sizeof *d);
    for (size_t i = 0; i <= n; i++)
        for (size_t j = 0; j <= m; j++) {
            size_t v;
            if (i == 0) v = j;
            else if (j == 0) v = i;
            else {
                v = d[(i - 1) * (m + 1) + j - 1] + (a[i - 1] != b[j - 1]);
                if (d[(i - 1) * (m + 1) + j] + 1 < v) v = d[(i - 1) * (m + 1) + j] + 1;
                if (d[i * (m + 1) + j - 1] + 1 < v) v = d[i * (m + 1) + j - 1] + 1;
            }
            d[i * (m + 1) + j] = v;
        }
    size_t r = d[n * (m + 1) + m];
    free(d);
    return r;
}

int main(void) {
    setbuf(stdout, NULL);
    char b[128];
    p3_strcpy(b, "hello world");
    printf("len %zu (expect 11)\n", p3_strlen(b));
    printf("cmp %d\n", p3_strcmp(b, "hello world"));
    p3_strrev(b);
    printf("rev %s (expect dlrow olleh)\n", b);
    p3_strrev(b);
    printf("chr o %d\n", p3_strchr(b, 'o'));
    printf("count l %zu (expect 3)\n", p3_count_char(b, 'l'));
    p3_toupper_all(b);
    printf("upper %s\n", b);
    char t[64];
    p3_strcpy(t, "   pad   ");
    p3_trim(t);
    printf("trim [%s] (expect [pad])\n", t);
    char *parts[16];
    size_t np = p3_split("a,b,c,d", ',', parts, 16);
    printf("split %zu:", np);
    for (size_t i = 0; i < np; i++) printf(" %s", parts[i]);
    printf("\n");
    char j[64];
    p3_join(parts, np, '-', j, sizeof j);
    printf("join %s (expect a-b-c-d)\n", j);
    for (size_t i = 0; i < np; i++) free(parts[i]);
    printf("words %zu (expect 2)\n", p3_count_words("hello world"));
    p3_strcpy(t, "  a   b  c ");
    p3_normalize_space(t);
    printf("norm [%s] (expect [a b c])\n", t);
    printf("starts %d ends %d\n", p3_starts_with("hello", "he"), p3_ends_with("hello", "lo"));
    printf("find wo %ld\n", p3_find("hello world", "wo"));
    char r[128];
    p3_rle_encode("aaabbbcccd", r, sizeof r);
    printf("rle %s\n", r);
    char d[128];
    p3_rle_decode(r, d, sizeof d);
    printf("unrle %s (expect aaabbbcccd)\n", d);
    printf("fnv %u djb2 %u\n", p3_hash_fnv("abc"), p3_hash_djb2("abc"));

    int bad = 0;
    if (p3_levenshtein("abc", "abc") != 0) bad = 1;
    if (p3_levenshtein("", "") != 0) bad = 1;
    if (p3_levenshtein("abc", "") != 3 || p3_levenshtein("", "abc") != 3) bad = 1;
    /* 随机串与逐格填表逐一对账，含长度差一半的情况 */
    unsigned seed = 12345;
    for (int t = 0; t < 200; t++) {
        seed = seed * 1664525u + 1013904223u;
        size_t n = seed % 48;
        seed = seed * 1664525u + 1013904223u;
        size_t m = seed % 48;
        char *x = malloc(n + 1), *y = malloc(m + 1);
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1664525u + 1013904223u;
            x[i] = "abc"[(seed >> 8) % 3];
        }
        x[n] = 0;
        if (t % 5 == 0) { /* 长度差一半 */
            m = n / 2;
            free(y); y = malloc(m + 1);
            memcpy(y, x, m); y[m] = 0;
        } else {
            for (size_t i = 0; i < m; i++) {
                seed = seed * 1664525u + 1013904223u;
                y[i] = "abc"[(seed >> 8) % 3];
            }
            y[m] = 0;
        }
        size_t got = p3_levenshtein(x, y), want = lev_table(x, y);
        if (got != want) {
            printf("levenshtein mismatch n=%zu m=%zu got=%zu want=%zu\n", n, m, got, want);
            bad = 1;
        }
        free(x);
        free(y);
    }
    printf("levenshtein checks %s\n", bad ? "FAIL" : "ok");
    return bad;
}
