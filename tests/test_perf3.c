#include <stdio.h>
#include <string.h>
#include <time.h>
#include "perf3.h"

#ifndef __has_feature
#define __has_feature(x) 0
#endif

#if defined(__GNUC__)
__attribute__((unused))
#endif
static double now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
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

    /* 不区分大小写比较：验收硬门限 */
    int bad = 0;
    bad += p3_casecmp("abc", "ABC") != 0;      /* 只差大小写 -> 相等 */
    bad += p3_casecmp("AbC dEf", "aBc DeF") != 0;
    bad += p3_casecmp("hello", "hello") != 0;  /* 完全相同 -> 相等 */
    bad += p3_casecmp("ABC", "ABC") != 0;
    bad += p3_casecmp("abc", "abcd") == 0;     /* 长度不同 -> 不相等 */
    bad += p3_casecmp("abcd", "abc") == 0;
    bad += p3_casecmp("", "") != 0;            /* 空串与空串 -> 相等 */
    bad += p3_casecmp("", "a") == 0;
    bad += p3_casecmp("a", "") == 0;
    bad += p3_casecmp("abc", "abd") == 0;      /* 内容不同 -> 不相等 */
    bad += p3_casecmp("!", "\x01") == 0;       /* 折叠不得误判非字母 */
    bad += p3_casecmp("[", "{") == 0;
    {
        /* 长串到一万：行为一致 */
        static char big1[10001], big2[10001];
        for (size_t i = 0; i < 10000; i++) { big1[i] = 'a' + (char)(i % 26); big2[i] = 'A' + (char)(i % 26); }
        bad += p3_casecmp(big1, big2) != 0;
        big2[9999] = '!';
        bad += p3_casecmp(big1, big2) == 0;
        big2[9999] = 'Z'; big1[9999] = 'z';
        bad += p3_casecmp(big1, big2) != 0;
    }
    printf("casecmp correctness %s\n", bad ? "FAIL" : "ok");

    /* 短串单次比较 <= 18 ns（min-of-7，抗抖动）；sanitizer 下不测性能 */
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || __has_feature(address_sanitizer)
    printf("casecmp short timing skipped (sanitizer build)\n");
#else
    double best = 1e18;
    volatile int sink = 0;
    for (int round = 0; round < 7; round++) {
        double t0 = now_ns();
        for (int i = 0; i < 200000; i++) sink += p3_casecmp("Hello World, foo", "hELLO wORLD, FOO");
        double dt = (now_ns() - t0) / 200000;
        if (dt < best) best = dt;
    }
    printf("casecmp short %.2f ns/cmp (budget 18) %s\n", best, best <= 18.0 ? "ok" : "FAIL");
    if (best > 18.0) bad++;
#endif
    return bad != 0;
}
