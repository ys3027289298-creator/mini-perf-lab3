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
    {
        /* 去空白：边界查询与原地结果，覆盖空串、全空白、两端空白、无空白 */
        const char *cases[][2] = {
            {"", ""}, {"   ", ""}, {"\t\n\v\f\r", ""}, {"a", "a"},
            {" a", "a"}, {"a ", "a"}, {"  a b  ", "a b"}, {"\t\n a \r\n", "a"},
        };
        int ok = 1;
        for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
            char u[64];
            p3_strcpy(u, cases[i][0]);
            p3_trim_span_t sp = p3_trim_span(u);
            size_t want_len = p3_strlen(cases[i][1]);
            if (sp.end - sp.start != want_len || p3_trim_len(u) != want_len) ok = 0;
            p3_trim(u);
            if (p3_strcmp(u, cases[i][1]) != 0) ok = 0;
        }
        printf("trim cases %s\n", ok ? "PASS" : "FAIL");
    }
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
    return 0;
}
