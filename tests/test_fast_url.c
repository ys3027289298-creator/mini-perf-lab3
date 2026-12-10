/* url 编码正确性测试：全字节空间、内嵌 NUL、往返、cap 截断、与 urllib 语义对齐。 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "p3_fast_url.h"
#include "perf3.h"

static int fails = 0;
#define CHECK(cond, msg) do { if (!(cond)) { printf("FAIL: %s\n", msg); fails++; } } while (0)

static int is_safe(unsigned char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
        || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}

int main(void) {
    /* 1. 全 256 字节逐一编码，格式 %XX 大写，保留字符原样 */
    for (int c = 0; c < 256; c++) {
        char in[1] = { (char)c };
        char out[8];
        size_t k = p3_url_encode_fast(in, 1, out, sizeof out);
        if (is_safe((unsigned char)c)) {
            CHECK(k == 1 && out[0] == (char)c && out[1] == 0, "safe byte passthrough");
        } else {
            static const char HX[] = "0123456789ABCDEF";
            CHECK(k == 3 && out[0] == '%' && out[1] == HX[c >> 4] && out[2] == HX[c & 15]
                  && out[3] == 0, "percent + uppercase hex");
        }
    }

    /* 2. 全 256 字节一次性编码（含内嵌 NUL），encoded_len 与实际一致，可往返 */
    unsigned char all[256];
    for (int i = 0; i < 256; i++) all[i] = (unsigned char)i;
    size_t need = p3_url_encoded_len((const char *)all, 256);
    char *enc = malloc(need + 1);
    size_t k = p3_url_encode_fast((const char *)all, 256, enc, need + 1);
    CHECK(k == need, "encoded_len matches output length");
    CHECK(enc[k] == 0, "NUL terminated");
    unsigned char *dec = malloc(257);
    size_t dk = p3_url_decode_fast(enc, k, (char *)dec, 257);
    CHECK(dk == 256 && memcmp(dec, all, 256) == 0, "round-trip all 256 bytes incl NUL");

    /* 3. 随机 fuzz：多种长度（跨 16/32 字节块边界），编→解还原 */
    srand(1234);
    for (int t = 0; t < 2000; t++) {
        size_t n = (size_t)(rand() % 200);
        unsigned char *buf = malloc(n ? n : 1);
        for (size_t i = 0; i < n; i++) buf[i] = (unsigned char)(rand() & 0xFF);
        size_t want = p3_url_encoded_len((const char *)buf, n);
        char *e = malloc(want + 1);
        size_t ek = p3_url_encode_fast((const char *)buf, n, e, want + 1);
        CHECK(ek == want, "fuzz encoded_len");
        /* 输出只允许：保留字符原样，或严格 %XX */
        const unsigned char *eu = (const unsigned char *)e;
        for (size_t i = 0; i < ek; ) {
            if (eu[i] == '%') {
                CHECK(i + 3 <= ek, "escape has two hex digits");
                i += 3;
            } else {
                CHECK(is_safe(eu[i]), "raw output byte is safe");
                i++;
            }
        }
        unsigned char *d = malloc(n + 1);
        size_t d2 = p3_url_decode_fast(e, ek, (char *)d, n + 1);
        CHECK(d2 == n && (n == 0 || memcmp(d, buf, n) == 0), "fuzz round-trip");
        free(buf); free(e); free(d);
    }

    /* 4. 旧 NUL 字符串接口与新接口结果一致 */
    const char *sample = "a b&c=d?e=f+g 中文~x.y";
    char old_out[512], new_out[512];
    size_t ok = p3_url_encode(sample, old_out, sizeof old_out);
    size_t nk = p3_url_encode_fast(sample, strlen(sample), new_out, sizeof new_out);
    CHECK(ok == nk && strcmp(old_out, new_out) == 0, "legacy wrapper == fast API");
    char back[256];
    p3_url_decode(old_out, back, sizeof back);
    CHECK(strcmp(back, sample) == 0, "legacy decode round-trip");

    /* 5. cap 截断：返回实际写入数，末尾 NUL，且是旧语义（转义三元组放不下就停） */
    const char *txt = "abc def ghi";   /* 两个空格 -> %20 */
    char small[8];
    size_t sk = p3_url_encode_fast(txt, strlen(txt), small, sizeof small);
    /* "abc%20d" 占 7 字节 + NUL；下一个 %20 三元组放不下 */
    CHECK(sk == 7 && memcmp(small, "abc%20d", 7) == 0 && small[7] == 0, "cap truncation");

    /* 6. cap=0 不写、只返回需要的长度；空输入 */
    CHECK(p3_url_encode_fast("abc", 3, NULL, 0) == 3, "cap 0 returns needed length");
    char e0[4];
    CHECK(p3_url_encode_fast("", 0, e0, sizeof e0) == 0 && e0[0] == 0, "empty input");

    /* 7. 解码边界：% 在末尾、%A 在末尾、非法十六进制按字面保留 */
    const char *weird = "x%41y%zz%4";
    char wout[32];
    size_t wk = p3_url_decode_fast(weird, strlen(weird), wout, sizeof wout);
    /* %41 -> A；%zz 原样；%4 原样 */
    CHECK(wk == strlen("xAy%zz%4") && strcmp(wout, "xAy%zz%4") == 0, "malformed escapes literal");

    free(enc); free(dec);
    if (fails == 0) printf("ALL OK\n");
    else printf("%d FAILURES\n", fails);
    return fails ? 1 : 0;
}
