/* p3_subst 正确性测试：断言失败即非零退出。
 * 用法：./test_subst            （按 CPU 自动分派）
 *       P3_SUBST_FORCE=scalar|avx2|avx512 ./test_subst  （强制内核级别） */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "subst.h"

static int g_fail = 0;
#define CHECK(cond, ...) do { \
    if (!(cond)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); \
                   printf(__VA_ARGS__); printf("\n"); g_fail = 1; } \
} while (0)

/* 确定性 LCG，避免测试依赖随机种子文件 */
static uint64_t rng_state = 0x123456789abcdef0ULL;
static uint32_t xrnd(void) {
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (uint32_t)(rng_state >> 32);
}

/* 标量参考：与 p3_subst_letters 同语义 */
static void ref_letters(const uint8_t *in, uint8_t *out, size_t n,
                        const uint8_t up[26], const uint8_t lo[26]) {
    for (size_t i = 0; i < n; i++) {
        uint8_t c = in[i];
        if (c >= 'a' && c <= 'z') out[i] = lo[c - 'a'];
        else if (c >= 'A' && c <= 'Z') out[i] = up[c - 'A'];
        else out[i] = c;
    }
}

static void test_rot13_maps(void) {
    uint8_t tab[256], up[26], lo[26];
    p3_subst_rot13_table(tab);
    p3_subst_rot13_alphabet(up, lo);

    /* 256 表与 26+26 表必须一致，且非字母恒等 */
    for (int c = 0; c < 256; c++) {
        uint8_t expect = (uint8_t)c;
        if (c >= 'a' && c <= 'z') expect = lo[c - 'a'];
        if (c >= 'A' && c <= 'Z') expect = up[c - 'A'];
        CHECK(tab[c] == expect, "rot13 table[%d]=%02x expect %02x", c, tab[c], expect);
    }
    /* 大小写各自的映射：ROT13 标准向量 */
    CHECK(lo[0] == 'n' && lo[13] == 'a' && lo[25] == 'm', "lower rot13 vectors");
    CHECK(up[0] == 'N' && up[13] == 'A' && up[25] == 'M', "upper rot13 vectors");

    /* 穷举 0..255 的缓冲：换一次符合参考，换两次回到原串 */
    uint8_t src[256], a[256], b[256];
    for (int i = 0; i < 256; i++) src[i] = (uint8_t)i;
    p3_subst_letters(src, a, 256, up, lo);
    ref_letters(src, b, 256, up, lo);
    CHECK(memcmp(a, b, 256) == 0, "exhaustive bytes vs reference");
    p3_subst_letters(a, b, 256, up, lo);
    CHECK(memcmp(b, src, 256) == 0, "rot13 twice restores all 256 bytes");
}

static void test_custom_mapping(size_t n) {
    /* 任意（不必自逆）的大小写置换，验证 SIMD 查表不依赖 ROT13 结构 */
    uint8_t up[26], lo[26], in[200000], out[200000], ref[200000];
    memset(in, 0, sizeof(in));
    for (int i = 0; i < 26; i++) { up[i] = (uint8_t)('A' + (i * 7 + 3) % 26);
                                  lo[i] = (uint8_t)('a' + (i * 5 + 11) % 26); }
    for (size_t i = 0; i < n && i < sizeof(in); i++)
        in[i] = (uint8_t)(xrnd() & 0xff);
    size_t len = n < sizeof(in) ? n : sizeof(in);
    p3_subst_letters(in, out, len, up, lo);
    ref_letters(in, ref, len, up, lo);
    CHECK(memcmp(out, ref, len) == 0, "custom letters n=%zu mismatch", n);

    /* 就地变换与非就地一致 */
    uint8_t *buf = malloc(len ? len : 1);
    memcpy(buf, in, len);
    p3_subst_letters_inplace(buf, len, up, lo);
    CHECK(memcmp(buf, ref, len) == 0, "inplace custom n=%zu mismatch", n);
    free(buf);
}

static void test_involution_pairs(void) {
    /* 构造自逆的大小写置换（两两交换），验证“换两次回原串”对任意映射成立 */
    uint8_t up[26], lo[26];
    for (int i = 0; i < 26; i++) { up[i] = (uint8_t)('A' + i); lo[i] = (uint8_t)('a' + i); }
    int pairs_lo[][2] = {{0, 12}, {1, 20}, {2, 7}, {3, 17}, {4, 25}, {5, 9}, {6, 14}, {8, 19}, {10, 22}, {11, 23}, {13, 18}, {15, 24}, {16, 21}};
    for (unsigned p = 0; p < sizeof(pairs_lo)/sizeof(pairs_lo[0]); p++) {
        int x = pairs_lo[p][0], y = pairs_lo[p][1];
        lo[x] = (uint8_t)('a' + y); lo[y] = (uint8_t)('a' + x);
        up[x] = (uint8_t)('A' + y); up[y] = (uint8_t)('A' + x);
    }
    const char *sample = "The quick brown Fox jumps over 13 lazy Dogs! "
                         "日志 log-line: 2026-12-11T02:31:00Z host-0 ok\n\tTAB and symbols: []{}();,./?@#$%^&*";
    size_t n = strlen(sample);
    uint8_t *buf = malloc(n + 1);
    memcpy(buf, sample, n + 1);
    p3_subst_letters_inplace(buf, n, up, lo);
    /* 确认确实发生了置换且非字母未动 */
    CHECK(memcmp(buf, sample, n) != 0, "involution map should change letters");
    p3_subst_letters_inplace(buf, n, up, lo);
    CHECK(memcmp(buf, sample, n) == 0, "custom involution twice must restore");
    free(buf);
}

static void test_apply_random_tables(void) {
    /* 完全任意的 256 表（含标点/高位字节映射），走 p3_subst_apply 分派路径 */
    size_t n = 200000;
    uint8_t *in = malloc(n), *out = malloc(n), *ref = malloc(n);
    for (size_t i = 0; i < n; i++) in[i] = (uint8_t)(xrnd() & 0xff);
    for (int t = 0; t < 8; t++) {
        uint8_t tab[256];
        for (int i = 0; i < 256; i++) tab[i] = (uint8_t)i;
        /* 随机洗牌 */
        for (int i = 255; i > 0; i--) { int j = xrnd() % (i + 1); uint8_t tmp = tab[i]; tab[i] = tab[j]; tab[j] = tmp; }
        for (size_t i = 0; i < n; i++) ref[i] = tab[in[i]];
        p3_subst_apply(in, out, n, tab);
        CHECK(memcmp(out, ref, n) == 0, "random table #%d mismatch (level=%s vbmi=%d)",
              t, p3_subst_level_name(), p3_subst_vbmi());
        p3_subst_apply_inplace(out, n, tab); /* out 此刻==ref；再施一次表不应等于... 仅验证不崩且与表查一致 */
        for (size_t i = 0; i < n; i++) ref[i] = tab[ref[i]];
        CHECK(memcmp(out, ref, n) == 0, "inplace apply random table #%d mismatch", t);
    }
    free(in); free(out); free(ref);
}

static void test_log_roundtrip_1m(void) {
    /* 贴近日志分布的 1.2M 串：字母/数字/空白/标点，双次 ROT13 还原 */
    const size_t N = 1200000;
    uint8_t *buf = malloc(N);
    static const char abc[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 .,:;=/-\n\t[](){}_@!?'\"";
    size_t ailen = strlen(abc);
    size_t pos = 0;
    while (pos < N) {
        const char *line = "2026-12-11T02:31:00Z host-0 user=alice action=login ip=10.0.0.1 req=9f3a2b status=200 lat=12ms ";
        size_t ll = strlen(line);
        for (size_t i = 0; i < ll && pos < N; i++) buf[pos++] = (uint8_t)line[i];
        size_t tail = 20 + xrnd() % 100;
        for (size_t i = 0; i < tail && pos < N; i++) buf[pos++] = (uint8_t)abc[xrnd() % ailen];
        if (pos < N) buf[pos++] = '\n';
    }
    uint8_t *orig = malloc(N);
    memcpy(orig, buf, N);
    uint8_t up[26], lo[26];
    p3_subst_rot13_alphabet(up, lo);
    p3_subst_letters_inplace(buf, N, up, lo);
    /* 置换后应与原文不同（日志含大量字母） */
    CHECK(memcmp(buf, orig, N) != 0, "1.2M log transform should change data");
    p3_subst_letters_inplace(buf, N, up, lo);
    CHECK(memcmp(buf, orig, N) == 0, "1.2M log double ROT13 must equal original");
    free(buf); free(orig);
}

int main(void) {
    setbuf(stdout, NULL);
    printf("p3_subst test: dispatch level=%s (code=%d), vbmi=%d\n",
           p3_subst_level_name(), p3_subst_level(), p3_subst_vbmi());

    test_rot13_maps();
    /* 覆盖标量尾块与各 SIMD 宽度边界 */
    size_t sizes[] = {0, 1, 2, 15, 16, 17, 31, 32, 33, 63, 64, 65, 127, 128, 129, 4096, 100000};
    for (unsigned i = 0; i < sizeof(sizes)/sizeof(sizes[0]); i++)
        test_custom_mapping(sizes[i]);
    test_involution_pairs();
    test_apply_random_tables();
    test_log_roundtrip_1m();

    if (g_fail) { printf("TEST_SUBST FAILED\n"); return 1; }
    printf("TEST_SUBST OK (all checks passed)\n");
    return 0;
}
