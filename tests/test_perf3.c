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

    /* ---- 第三批：高性能 RLE 解码 ---- */
    int fails = 0;
    #define CHECK(cond, name) do { \
        if (cond) printf("  ok  %s\n", name); \
        else { printf("FAIL  %s\n", name); fails++; } \
    } while (0)

    /* 零计数段必须跳过：0a 不产生任何字节 */
    {
        const unsigned char in[] = "3a0b2c";
        size_t in_n = sizeof(in) - 1;
        size_t need = p3_rle_dst_len(in, in_n);
        CHECK(need == 5, "dst_len 含零段=5");
        unsigned char out[16];
        size_t got = p3_rle_decode_n(in, in_n, out, sizeof out);
        CHECK(got == 5 && memcmp(out, "aaacc", 5) == 0, "零计数段跳过");
    }
    /* 二进制安全：字面字节可以是 NUL，输入不靠 strlen 定长 */
    {
        /* "3" + NUL字面 + "2" + NUL字面 = 3 个 0x00 再接 2 个 0x00，共 5 字节输出 */
        unsigned char in[] = {'3', 0, '2', 0};
        size_t in_n = sizeof(in);
        size_t need = p3_rle_dst_len(in, in_n);
        CHECK(need == 5, "dst_len 二进制安全");
        unsigned char out[8];
        size_t got = p3_rle_decode_n(in, in_n, out, sizeof out);
        int ok = got == 5;
        for (size_t i = 0; ok && i < 5; i++) if (out[i] != 0) ok = 0;
        CHECK(ok, "NUL 字面字节解码");
    }
    /* 二进制安全：高字节（0xFF）字面量也不能被误判成数字 */
    {
        unsigned char in[] = {'2', 0xFF, '1', 'Z'};
        unsigned char out[8];
        size_t got = p3_rle_decode_n(in, sizeof(in), out, sizeof out);
        CHECK(got == 3 && out[0] == 0xFF && out[1] == 0xFF && out[2] == 'Z',
              "0xFF 字面字节解码");
    }
    /* 长 run 走 memset 路径，结果仍逐字节正确 */
    {
        const unsigned char in[] = "1000q";
        size_t in_n = sizeof(in) - 1;
        size_t need = p3_rle_dst_len(in, in_n);
        unsigned char *out = (unsigned char *)malloc(need);
        size_t got = p3_rle_decode_n(in, in_n, out, need);
        int ok = got == 1000;
        for (size_t i = 0; ok && i < 1000; i++) if (out[i] != 'q') ok = 0;
        CHECK(ok, "1000 长 run memset 正确");
        free(out);
    }
    /* alloc 接口：精确分配，长度回传，可用 p3_free 释放 */
    {
        const unsigned char in[] = "4a3b";
        size_t ln = 999;
        unsigned char *out = p3_rle_decode_alloc(in, sizeof(in) - 1, &ln);
        CHECK(out && ln == 7 && memcmp(out, "aaaabbb", 7) == 0, "alloc 解码");
        p3_free(out);
    }
    /* cap 不足必须报错而不是溢出写 */
    {
        const unsigned char in[] = "10z";
        unsigned char out[5];
        CHECK(p3_rle_decode_n(in, sizeof(in) - 1, out, sizeof out) == (size_t)-1, "cap 不足报错");
    }
    /* 非法格式：缺数字 / 末尾只有数字 / 空输入 */
    {
        const unsigned char bad1[] = "a3b";
        const unsigned char bad2[] = "12";
        CHECK(p3_rle_dst_len(bad1, sizeof(bad1) - 1) == (size_t)-1, "缺数字报错");
        CHECK(p3_rle_dst_len(bad2, sizeof(bad2) - 1) == (size_t)-1, "末尾悬空数字报错");
        size_t ln = 1;
        CHECK(p3_rle_decode_alloc(bad1, sizeof(bad1) - 1, &ln) == NULL, "alloc 非法输入返回 NULL");
        unsigned char empty[1];
        CHECK(p3_rle_dst_len(empty, 0) == 0
              && p3_rle_decode_n(empty, 0, empty, 0) == 0, "空输入解出空");
    }
    /* 旧接口行为保持：cap 截断且仍 NUL 结尾 */
    {
        char small[4];
        size_t got = p3_rle_decode("5a", small, sizeof small);
        CHECK(got == 3 && small[3] == 0 && small[0] == 'a', "旧接口截断+NUL");
    }
    if (fails) { printf("RLE 测试失败 %d 项\n", fails); return 1; }
    printf("fnv %u djb2 %u\n", p3_hash_fnv("abc"), p3_hash_djb2("abc"));
    return 0;
}
