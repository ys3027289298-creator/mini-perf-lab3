/*
 * 旧实现的逐字副本，只用于验收基准里的 A/B 对照。
 * 与 src/perf3.c 里原先的 p3_b64_encode_str 一致（strlen + 逐 3 字节组查表）。
 * 不属于产品代码；符号加旧实现前缀避免和库里的新实现重名。
 */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

size_t p3_b64_encode_str_old_bounded(const char *s, size_t n, char *out, size_t cap);

static size_t old_strlen(const char *s) {
    size_t n = 0;
    while (s[n]) n++;
    return n;
}

size_t p3_b64_encode_str_old(const char *s, char *out, size_t cap) {
    return p3_b64_encode_str_old_bounded(s, old_strlen(s), out, cap);
}

/* 同上，但按显式长度处理（不调 strlen），用来编码含任意字节的输入 */
size_t p3_b64_encode_str_old_bounded(const char *s, size_t n, char *out, size_t cap) {
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t k = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)(unsigned char)s[i] << 16;
        if (i + 1 < n) v |= (uint32_t)(unsigned char)s[i + 1] << 8;
        if (i + 2 < n) v |= (uint32_t)(unsigned char)s[i + 2];
        if (k + 4 >= cap) break;
        out[k++] = B64[(v >> 18) & 63];
        out[k++] = B64[(v >> 12) & 63];
        out[k++] = (i + 1 < n) ? B64[(v >> 6) & 63] : '=';
        out[k++] = (i + 2 < n) ? B64[v & 63] : '=';
    }
    if (cap) out[k < cap ? k : cap - 1] = 0;
    return k;
}

/*
 * 基线（对照）的 Python 打包方式：和 python/perf3.py 里原来的 b64 一样，
 * 把输入放进 create_string_buffer 的 .value（多一次整串拷贝），
 * 编码完再 .value（再一次整串拷贝）。只用于验收基准。
 */
size_t p3_b64_encode_str_old_packed(const char *s, size_t n, char *out, size_t cap) {
    /* 原绑定的输入缓冲：buf.value = s.encode()，先把输入拷进缓冲（第一份整串拷贝） */
    char *inbuf = (char *)malloc(n + 1);
    if (!inbuf) return 0;
    memcpy(inbuf, s, n);
    inbuf[n] = 0;
    size_t need = (n + 2) / 3 * 4;
    /* create_string_buffer(cap) 起步就是 cap 字节；旧代码给的是固定 4096 或
     * 按调用方给的容量，这里按完整输出长度分配，代表服务里的实际容量 */
    char *outbuf = (char *)calloc(need + 1, 1);
    if (!outbuf) { free(inbuf); return 0; }
    size_t k = p3_b64_encode_str_old_bounded(inbuf, n, outbuf, need + 1);
    /* 第三份整串：buf.value 读回输出缓冲；Python 侧再 .decode() 出 str */
    char *result = (char *)malloc(k + 1);
    if (!result) { free(outbuf); free(inbuf); return 0; }
    memcpy(result, outbuf, k + 1);
    size_t result_len = k > cap ? 0 : k;
    size_t copy_out = result_len < cap ? result_len : cap;
    memcpy(out, result, copy_out);
    if (cap) out[copy_out < cap ? copy_out : cap - 1] = 0;
    free(result);
    free(outbuf);
    free(inbuf);
    return copy_out;
}
