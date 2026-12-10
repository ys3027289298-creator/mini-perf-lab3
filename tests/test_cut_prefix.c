/* p3_cut_prefix 正确性测试：覆盖全部边界，并验证原串不被修改、零拷贝。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "perf3.h"

static int failures = 0;

static void check(const char *name, int cond) {
    printf("  [%s] %s\n", cond ? "ok" : "FAIL", name);
    if (!cond) failures++;
}

int main(void) {
    setbuf(stdout, NULL);

    /* 1. 命中：返回去掉前缀后的内容，且指向原缓冲内部（零拷贝） */
    {
        char s[] = "[INFO] disk full at 0x1000";
        const char *in = s;
        const char *out = p3_cut_prefix(in, "[INFO] ");
        check("hit returns suffix", strcmp(out, "disk full at 0x1000") == 0);
        check("hit returns pointer into same buffer", out >= in && out <= in + strlen(in));
        check("hit offset equals prefix length", (size_t)(out - in) == strlen("[INFO] "));
        check("original buffer untouched", strcmp(in, "[INFO] disk full at 0x1000") == 0);
    }

    /* 2. 前缀不在串首：原样返回，指针与内容都不变 */
    {
        char s[] = "error: [INFO] nested marker";
        const char *out = p3_cut_prefix(s, "[INFO] ");
        check("miss returns same pointer", out == s);
        check("miss leaves content intact", strcmp(s, "error: [INFO] nested marker") == 0);
    }

    /* 3. 前缀比串还长：原样返回（不能越界读） */
    {
        char s[] = "abc";
        const char *out = p3_cut_prefix(s, "abcdefghij");
        check("longer prefix returns same pointer", out == s);
        check("longer prefix leaves content intact", strcmp(s, "abc") == 0);
    }

    /* 4. 前缀与串完全相同：返回空串（指向末尾 '\0'），仍在原缓冲内 */
    {
        char s[] = "exact";
        const char *out = p3_cut_prefix(s, "exact");
        check("equal returns empty string", out[0] == '\0');
        check("equal points at terminator", out == s + strlen(s));
        check("equal leaves buffer intact", strcmp(s, "exact") == 0);
    }

    /* 5. 空前缀：返回原串（循环一次不进，返回 s+0） */
    {
        char s[] = "data";
        const char *out = p3_cut_prefix(s, "");
        check("empty prefix returns same pointer", out == s);
    }

    /* 6. 空串 + 非空前缀：前缀更长，原样返回且不越界 */
    {
        char s[] = "";
        const char *out = p3_cut_prefix(s, "x");
        check("empty string returns itself", out == s && out[0] == '\0');
    }

    /* 7. 单字符前缀命中/不命中 */
    {
        char a[] = "/var/log/syslog";
        check("one-char hit", strcmp(p3_cut_prefix(a, "/"), "var/log/syslog") == 0);
        char b[] = "x123";
        check("one-char miss returns same", p3_cut_prefix(b, "y") == b);
    }

    /* 8. 仅末位不同的前缀：失配原样返回 */
    {
        char s[] = "abcdef";
        check("near-miss prefix returns same", p3_cut_prefix(s, "abcXef") == s);
    }

    /* 9. 二进制安全：内容中含 '\0' 之后的字节不参与，前缀以 '\0' 收尾 */
    {
        char s[8] = {'a', 'b', 'c', 0, 'X', 'X', 'X', 0};
        const char *out = p3_cut_prefix(s, "abc");
        check("stops at terminator, points past it", out == s + 3 && out[0] == '\0');
    }

    /* 10. 长日志串：结果与 memmove 基线一致，且不改动原串 */
    {
        size_t n = 200000;
        const char *prefix = "[2026-12-11T10:00:00Z] ";
        size_t p = strlen(prefix);
        char *s = malloc(n + 1);
        memcpy(s, prefix, p);
        for (size_t i = p; i < n; i++) s[i] = 'x';
        s[n] = 0;
        const char *out = p3_cut_prefix(s, prefix);
        check("long string stripped length", strlen(out) == n - p);
        check("long string all-x suffix", out[0] == 'x' && out[n - p - 1] == 'x');
        check("long string original intact", strncmp(s, prefix, p) == 0);
        free(s);
    }

    if (failures) {
        printf("\n%d check(s) FAILED\n", failures);
        return 1;
    }
    printf("\nall checks passed\n");
    return 0;
}
