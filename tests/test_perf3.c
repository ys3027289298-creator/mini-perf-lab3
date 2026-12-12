#include <stdio.h>
#include <string.h>
#include "perf3.h"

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
    char e[32];
    p3_strcpy(e, "hello world");
    size_t en = p3_erase(e, 5, 3);
    printf("erase [%s] %zu (expect [hellorld] 8)\n", e, en);
    p3_strcpy(e, "hello world");
    en = p3_erase(e, 5, 0);
    printf("erase-len0 [%s] %zu (expect [hello world] 11)\n", e, en);
    p3_strcpy(e, "hello world");
    en = p3_erase(e, 8, 100);
    printf("erase-tail [%s] %zu (expect [hello wo] 8)\n", e, en);
    p3_strcpy(e, "hello world");
    en = p3_erase(e, 11, 5);
    printf("erase-at-end [%s] %zu (expect [hello world] 11)\n", e, en);
    p3_strcpy(e, "x");
    en = p3_erase(e, 0, 1);
    printf("erase-one [%s] %zu (expect [] 0)\n", e, en);
    return 0;
}
