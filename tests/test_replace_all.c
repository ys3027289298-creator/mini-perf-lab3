/*
 * test_replace_all.c —— p3_replace_all 的正确性与边界测试。
 *
 * 逐条对应任务书硬约束：
 *   R1 串里所有该字符（子串）都被换掉，不只第一个；
 *   R2 换完之后长度等于该有的长度（返回值与 NUL 终止一致）；
 *   R3 换的比原串长时长度跟着变长；
 *   R4 换的为空时长度变短（删掉全部命中）；
 *   R5 性能在 bench_replace_all 里单独记账（本文件只做功能与边界）。
 * 另含：无命中原样、from 为空原样、命中在首尾、相邻命中、自重叠
 * （"aaa" 把 "aa" 换成 "b" 得 "ba"，与 Python str.replace 同语义）、
 * to 含 from、金丝雀字节（越界检测）、与独立标量 oracle 在三万随机
 * 用例上差分。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "perf3.h"

static int fails = 0;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); fails++; } \
} while (0)

/* 独立标量 oracle：从左到右、不重叠，与 Python str.replace 同语义。
 * 不与实现共享任何代码路径；cap 给足，不测试截断。 */
static size_t oracle_replace(const char *s, const char *from, const char *to,
                             char *out, size_t cap) {
    size_t lf = strlen(from), lt = strlen(to), n = strlen(s), k = 0;
    if (!lf) {
        for (size_t i = 0; i <= n && i < cap; i++) out[i] = s[i];
        return n;
    }
    for (size_t i = 0; i < n; ) {
        if (i + lf <= n && memcmp(s + i, from, lf) == 0) {
            for (size_t j = 0; j < lt && k + 1 < cap; j++) out[k++] = to[j];
            i += lf;
        } else if (k + 1 < cap) {
            out[k++] = s[i++];
        } else {
            i++;
        }
    }
    out[k] = 0;
    return k;
}

/* 金丝雀缓冲：前后哨兵字节，替换只允许动 [FRONT, FRONT+work) 区间。 */
static void one_case(const char *in, const char *from, const char *to,
                     const char *expect, const char *tag) {
    enum { FRONT = 16, TAIL = 16, CAP = 256 };
    unsigned char buf[CAP];
    memset(buf, 0xCC, sizeof buf);
    char *s = (char *)buf + FRONT;
    size_t n = strlen(in);
    memcpy(s, in, n + 1);

    size_t got = p3_replace_all(s, CAP - FRONT - TAIL, from, to);
    size_t want = strlen(expect);

    CHECK(got == want, tag);
    CHECK(strlen(s) == want, tag);
    CHECK(memcmp(s, expect, want + 1) == 0, tag);
    for (int i = 0; i < FRONT; i++)
        CHECK(buf[i] == 0xCC, "canary: 头部哨兵被踩");
    /* 结果串末尾到工作区末尾之间允许留旧字节（原地缩串不回填），
     * 只有工作区之外才是不许动的哨兵。 */
    for (size_t i = CAP - TAIL; i < CAP; i++)
        CHECK(buf[i] == 0xCC, "canary: 尾部哨兵被踩");
    if (got != want || memcmp(s, expect, want + 1) != 0)
        printf("  case [%s]: in=%s from=%s to=%s -> [%s] ret=%zu, want [%s] len=%zu\n",
               tag, in, from, to, s, got, expect, want);
}

static unsigned rng_state = 20261212u;
static unsigned xr(void) { rng_state = rng_state * 1103515245u + 12345u; return rng_state; }

int main(void) {
    setbuf(stdout, NULL);

    /* R1：串里三个该字符全部换掉（回归“只换第一个”） */
    one_case("aXbXcX", "X", "Y", "aYbYcY", "R1 三处全换");
    one_case("XXX", "X", "Y", "YYY", "R1 相邻三处全换");
    one_case("a-ab-ab-", "ab", "cd", "a-cd-cd-", "R1 多字符 from 全换");

    /* R2/R3：换的更长，长度跟着变长 */
    one_case("aXb", "X", "XYZ", "aXYZb", "R3 变长");
    one_case("XaXaX", "X", "ab", "abaabaab", "R3 首中尾命中变长");
    one_case("ab", "ab", "abcd", "abcd", "R3 整串命中变长");

    /* R2/R4：换的为空，长度变短（全部删掉） */
    one_case("aXbXc", "X", "", "abc", "R4 换空变短");
    one_case("XXX", "X", "", "", "R4 全删成空串");
    one_case("aYYbYYc", "YY", "", "abc", "R4 多字符换空");

    /* 等长替换 */
    one_case("hello", "l", "L", "heLLo", "等长替换");

    /* 无命中 / from 为空：原样返回 */
    one_case("abc", "z", "Q", "abc", "无命中原样");
    one_case("abc", "", "Q", "abc", "from 空原样");
    one_case("", "X", "Y", "", "空串原样");

    /* 自重叠：从左到右不重叠，"aaa" 换 "aa" -> "ba"（同 str.replace） */
    one_case("aaa", "aa", "b", "ba", "自重叠靠左");
    one_case("aaaa", "aa", "b", "bb", "自重叠两命中");
    one_case("aaaaa", "aa", "b", "bba", "自重叠余一");

    /* to 含 from：不回溯重扫 */
    one_case("aXb", "X", "XY", "aXYb", "to 含 from");
    one_case("aXb", "X", "XX", "aXXb", "to 为 from 重复");

    /* 随机差分：小字母表保证命中频繁，from 1-3 字符，to 0-4 字符 */
    {
        static const char ALPHA[] = "abX";
        char in[64], from[8], to[8], want[256], got_buf[256];
        int fuzz_bad = 0;
        for (int t = 0; t < 30000; t++) {
            size_t ni = xr() % 40;
            for (size_t i = 0; i < ni; i++) in[i] = ALPHA[xr() % 3];
            in[ni] = 0;
            size_t nf = 1 + xr() % 3;
            for (size_t i = 0; i < nf; i++) from[i] = ALPHA[xr() % 3];
            from[nf] = 0;
            size_t nt = xr() % 5;
            for (size_t i = 0; i < nt; i++) to[i] = ALPHA[xr() % 3];
            to[nt] = 0;

            size_t wl = oracle_replace(in, from, to, want, sizeof want);
            size_t cap = (wl > ni ? wl : ni) + 2;
            if (cap > sizeof got_buf) cap = sizeof got_buf;
            memcpy(got_buf, in, ni + 1);
            size_t gl = p3_replace_all(got_buf, cap, from, to);
            if (gl != wl || memcmp(got_buf, want, wl + 1) != 0) {
                printf("FAIL: fuzz in=%s from=%s to=%s -> [%s] ret=%zu, want [%s] len=%zu\n",
                       in, from, to, got_buf, gl, want, wl);
                fuzz_bad++;
                if (fuzz_bad > 5) break;
            }
        }
        CHECK(fuzz_bad == 0, "三万随机差分 vs oracle");
    }

    if (fails) {
        printf("test_replace_all: %d 处失败\n", fails);
        return 1;
    }
    printf("test_replace_all: 全部通过\n");
    return 0;
}
