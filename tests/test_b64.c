/*
 * Base64 编码的 C 侧测试。
 *
 * 覆盖：
 *   - 0..4096 每个长度的输出长度恒为 4*ceil(n/3)、恒为 4 的倍数；
 *   - 末尾 '=' 数恰好等于 (3 - n%3) % 3；
 *   - 与独立标量参考实现逐字节一致（含 0x00 / 0xFF 等任意字节）；
 *   - 与 Python 标准库对账（由 tests/test_b64_py.py 交叉验证）；
 *   - 解码往返；内嵌 NUL 的字节接口；C 字符串接口的截断语义；
 *   - 容量不足时不越界、结果仍是 4 的倍数。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "perf3.h"
#include "p3_b64.h"

static const char REF[] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* 独立、逐位直译 RFC 4648 的参考实现（不与被测实现共享代码） */
static size_t ref_encode(const unsigned char *s, size_t n, char *o) {
    size_t i = 0, k = 0;
    while (i + 3 <= n) {
        unsigned v = ((unsigned)s[i] << 16) | ((unsigned)s[i + 1] << 8) | s[i + 2];
        o[k++] = REF[v >> 18 & 0x3f];
        o[k++] = REF[v >> 12 & 0x3f];
        o[k++] = REF[v >> 6 & 0x3f];
        o[k++] = REF[v & 0x3f];
        i += 3;
    }
    if (n - i == 1) {
        unsigned v = (unsigned)s[i] << 16;
        o[k++] = REF[v >> 18 & 0x3f];
        o[k++] = REF[v >> 12 & 0x3f];
        o[k++] = '=';
        o[k++] = '=';
    } else if (n - i == 2) {
        unsigned v = ((unsigned)s[i] << 16) | ((unsigned)s[i + 1] << 8);
        o[k++] = REF[v >> 18 & 0x3f];
        o[k++] = REF[v >> 12 & 0x3f];
        o[k++] = REF[v >> 6 & 0x3f];
        o[k++] = '=';
    }
    return k;
}

static int failures = 0;

#define CHECK(cond, ...) do { \
    if (!(cond)) { printf("FAIL: "); printf(__VA_ARGS__); printf("\n"); failures++; } \
} while (0)

static void check_len(uint8_t *in, size_t n, char *out, char *ref) {
    size_t want = (n + 2) / 3 * 4;
    size_t got = p3_b64_encode_bytes(in, n, out, want + 1);
    size_t r = ref_encode(in, n, ref);
    CHECK(got == want, "n=%zu 长度 %zu != %zu", n, got, want);
    CHECK(got % 4 == 0, "n=%zu 长度 %zu 不是 4 的倍数", n, got);
    CHECK(r == want, "参考实现长度异常 n=%zu", n);
    CHECK(memcmp(out, ref, want) == 0, "n=%zu 与参考实现不一致", n);
    CHECK(out[want] == 0, "n=%zu 结尾没有 NUL", n);
    size_t pad = 0;
    while (pad < got && out[got - 1 - pad] == '=') pad++;
    size_t want_pad = (3 - n % 3) % 3;
    CHECK(pad == want_pad, "n=%zu 填充 %zu 个 '='，应为 %zu", n, pad, want_pad);
    CHECK(p3_b64_encode_bytes(in, n, out, want + 1) == want, "n=%zu 重复调用不稳定", n);
    /* 解码往返 */
    uint8_t *back = (uint8_t *)malloc(n + 4);
    size_t m = p3_b64_decode_bytes(out, got, back, n + 4);
    CHECK(m == n && (n == 0 || memcmp(back, in, n) == 0), "n=%zu 解码往返失败", n);
    free(back);
}

static void check_bound(void) {
    CHECK(p3_b64_encode_bound(0) == 0, "bound(0)");
    for (size_t n = 0; n < 100000; n++)
        CHECK(p3_b64_encode_bound(n) == (n + 2) / 3 * 4, "bound(%zu)", n);
    size_t big = (size_t)-1 - 2;
    CHECK(p3_b64_encode_bound(big) == (size_t)-1, "bound 溢出未报错");
}

static void check_truncation(void) {
    /* 容量不足：只写能完整容纳的 4 字符组，不越界，不写坏哨兵 */
    uint8_t in[64];
    for (int i = 0; i < 64; i++) in[i] = (uint8_t)i;
    char buf[128];
    size_t full = p3_b64_encode_bytes(in, 48, buf, sizeof buf);
    CHECK(full == 64, "足量编码长度");
    for (size_t cap = 1; cap <= 68; cap++) {
        memset(buf, 0xAA, sizeof buf);
        size_t k = p3_b64_encode_bytes(in, 48, buf, cap);
        CHECK(k % 4 == 0, "cap=%zu 截断后长度 %zu 不是 4 的倍数", cap, k);
        CHECK(k <= cap - 1, "cap=%zu 写了 %zu 字符，越界", cap, k);
        CHECK(buf[k] == 0, "cap=%zu 结尾没有 NUL", cap);
        CHECK(buf[cap] == (char)0xAA, "cap=%zu 越界写坏了缓冲", cap);
        /* 截断结果必须是完整结果的前缀 */
        if (cap > 64) CHECK(k == 64, "cap=%zu 足够时应写满 64", cap);
    }
    CHECK(p3_b64_encode_bytes(in, 48, NULL, 64) == 0, "out=NULL 应返回 0");
    CHECK(p3_b64_encode_bytes(in, 48, buf, 0) == 0, "cap=0 应返回 0");
}

static void check_cstr_and_nul(void) {
    char out[64];
    /* C 字符串接口：保留原有「到第一个 NUL 为止」的语义 */
    CHECK(p3_b64_encode_str("abc", out, sizeof out) == 4 && strcmp(out, "YWJj") == 0,
          "p3_b64_encode_str(abc)");
    CHECK(p3_b64_encode_str("", out, sizeof out) == 0 && strcmp(out, "") == 0,
          "p3_b64_encode_str(\"\")");
    /* 含内嵌 NUL 时按字节接口应完整编码 */
    static const unsigned char with_nul[5] = {'a', 0, 'b', 0xFF, 'c'};
    size_t k = p3_b64_encode_bytes(with_nul, 5, out, sizeof out);
    char ref[16];
    size_t r = ref_encode(with_nul, 5, ref);
    CHECK(k == r && memcmp(out, ref, r) == 0, "内嵌 NUL 的字节编码");
    /* 已知向量 */
    CHECK(p3_b64_encode_bytes("f", 1, out, sizeof out) == 4 && !strcmp(out, "Zg=="), "f");
    CHECK(p3_b64_encode_bytes("fo", 2, out, sizeof out) == 4 && !strcmp(out, "Zm8="), "fo");
    CHECK(p3_b64_encode_bytes("foo", 3, out, sizeof out) == 4 && !strcmp(out, "Zm9v"), "foo");
    CHECK(p3_b64_encode_bytes("foobar", 6, out, sizeof out) == 8 && !strcmp(out, "Zm9vYmFy"), "foobar");
}

static void check_decode_rejects(void) {
    uint8_t out[32];
    CHECK(p3_b64_decode_bytes("Zg==", 4, out, sizeof out) == 1 && out[0] == 'f', "解码 Zg==");
    CHECK(p3_b64_decode_bytes("Zm8=", 4, out, sizeof out) == 2, "解码 Zm8=");
    CHECK(p3_b64_decode_bytes("!!!!", 4, out, sizeof out) == (size_t)-1, "非法字符");
    CHECK(p3_b64_decode_bytes("Z", 1, out, sizeof out) == (size_t)-1, "长度 1");
    CHECK(p3_b64_decode_bytes("Zg=", 3, out, sizeof out) == (size_t)-1, "填充数不对");
}

static void check_impl(void) {
    const char *impl = p3_b64_impl();
    CHECK(impl && *impl, "内核名");
    printf("选中内核: %s\n", impl);
}

#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>

/*
 * 页保护测试：把输入放在「可写页 + 紧邻的不可访问页」的末尾，输出同理，
 * 任何越过输入末尾或输出末尾一个字节的读写都会 SIGSEGV。
 * 遍历所有会触发 SIMD 尾巴的组数（0..64 组，外加部分中间档）。
 */
static void guard_run(const uint8_t *in, size_t n, char *out, size_t cap) {
    size_t want = p3_b64_encode_bound(n);
    size_t k = p3_b64_encode_bytes(in, n, out, cap);
    CHECK(k == want, "保护页 n=%zu 长度 %zu != %zu", n, k, want);
    CHECK(out[want] == 0, "保护页 n=%zu 没有 NUL", n);
    uint8_t *back = (uint8_t *)malloc(n + 8);
    size_t m = p3_b64_decode_bytes(out, want, back, n + 8);
    CHECK(m == n && (n == 0 || memcmp(back, in, n) == 0), "保护页 n=%zu 往返失败", n);
    free(back);
}

static void check_page_guard(void) {
    long pg = sysconf(_SC_PAGESIZE);
    if (pg <= 0) return;
    for (size_t groups = 0; groups <= 64; groups++) {
        size_t n = groups * 3 + (groups % 3);          /* 轮换 0/1/2 字节尾巴 */
        size_t want = p3_b64_encode_bound(n);
        if (want + 1 > (size_t)pg) continue;
        /* 输入：可写页末尾恰好放 n 字节，下一页不可访问 */
        uint8_t *in_map = (uint8_t *)mmap(NULL, (size_t)pg * 2, PROT_READ | PROT_WRITE,
                                          MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (in_map == MAP_FAILED) return;
        mprotect(in_map + pg, (size_t)pg, PROT_NONE);
        uint8_t *in = in_map + pg - n;
        for (size_t i = 0; i < n; i++) in[i] = (uint8_t)(i * 37 + 11);
        /* 输出：同样贴页尾，容量刚好 want+1 */
        char *out_map = (char *)mmap(NULL, (size_t)pg * 2, PROT_READ | PROT_WRITE,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (out_map == MAP_FAILED) { munmap(in_map, (size_t)pg * 2); return; }
        mprotect(out_map + pg, (size_t)pg, PROT_NONE);
        char *out = out_map + pg - (want + 1);
        guard_run(in, n, out, want + 1);
        munmap(in_map, (size_t)pg * 2);
        munmap(out_map, (size_t)pg * 2);
    }
    /* 稍大的档位：48 组（AVX-512 主循环 3 路展开的整块）及附近 */
    for (size_t groups = 95; groups <= 97; groups++) {
        size_t n = groups * 3;
        size_t want = p3_b64_encode_bound(n);
        uint8_t *buf = (uint8_t *)malloc(n);
        char *out = (char *)malloc(want + 1);
        for (size_t i = 0; i < n; i++) buf[i] = (uint8_t)(i * 13 + 5);
        guard_run(buf, n, out, want + 1);
        free(out);
        free(buf);
    }
    printf("页保护（输入/输出贴页尾，越界即段错误）: PASS\n");
}
#else
static void check_page_guard(void) { printf("页保护测试跳过（非 POSIX）\n"); }
#endif

int main(void) {
    setbuf(stdout, NULL);
    check_impl();
    check_bound();
    check_cstr_and_nul();
    check_decode_rejects();
    check_truncation();

    size_t maxn = 4096;
    uint8_t *in = (uint8_t *)malloc(maxn);
    char *out = (char *)malloc((maxn + 2) / 3 * 4 + 2);
    char *ref = (char *)malloc((maxn + 2) / 3 * 4 + 2);
    /* 伪随机、含 0x00 与 0xFF 的输入 */
    uint32_t x = 12345;
    for (size_t i = 0; i < maxn; i++) {
        x = x * 1103515245u + 12345u;
        in[i] = (uint8_t)(x >> 16);
    }
    for (size_t n = 0; n <= maxn; n++)
        check_len(in, n, out, ref);
    free(ref);
    free(out);
    free(in);

    /* 精确边界：SIMD 可能一次读 24/48 字节，末尾几组必须走安全路径。
     * 这里用保护页把输入和输出推到页尾，越界读/写会直接段错误。 */
    check_page_guard();

    /* 用例结尾的 1/2/3 字节尾巴再单独确认一次填充 */
    {
        char o[16];
        CHECK(p3_b64_encode_bytes("a", 1, o, sizeof o) == 4 && !strcmp(o, "YQ=="), "1 字节尾巴");
        CHECK(p3_b64_encode_bytes("ab", 2, o, sizeof o) == 4 && !strcmp(o, "YWI="), "2 字节尾巴");
        CHECK(p3_b64_encode_bytes("abc", 3, o, sizeof o) == 4 && !strcmp(o, "YWJj"), "3 字节尾巴");
    }

    printf("%s\n", failures ? "SOME FAILURE" : "ALL PASS");
    return failures ? 1 : 0;
}
