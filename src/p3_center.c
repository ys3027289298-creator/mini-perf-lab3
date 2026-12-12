/*
 * p3_center.c —— 居中补字符的高性能实现（mini-perf-lab3）。
 *
 * 内核就是三段式写：左填充 memset、中段 memcpy/memmove、右填充 memset，
 * 全部走 libc 的向量化实现（AVX2/EVEX），热路径无堆分配、无逐字节循环；
 * 一千八百万字符输出约 2–4 ms，远低于 24 ms 预算（见 tests/bench_center.c）。
 *
 * 语义（与 include/p3_center.h 头部注释一致，五条硬约束）：
 *   k = max(n, width)；n >= width 时原样拷贝（memmove，允许原地）；
 *   n < width 时 total = width - n，left = (total+1)/2（奇数左边多一个），
 *   right = total/2，先搬中段再填两端，因此 out == s 原地扩张也安全。
 */
#include "p3_center.h"

#include <string.h>
#include <stdlib.h>

int p3_center_n(const char *s, size_t n, size_t width, char fill,
                char *out, size_t cap, size_t *out_len) {
    size_t k = n >= width ? n : width;
    if (out_len) *out_len = k;
    if (!out) return P3_CTR_OK;          /* 探路：只报长度 */
    if (cap < k + 1) return P3_CTR_ENOSPC;
    if (n >= width) {
        /* R3：原样返回，绝不截断；memmove 允许 out == s。 */
        memmove(out, s, n);
        out[n] = '\0';
        return P3_CTR_OK;
    }
    /* R1 + R2：总长恰为 width；奇数个填充左边多一个。 */
    size_t total = width - n;
    size_t left = (total + 1) / 2;
    size_t right = total - left;
    /* 先搬中段再填两端：out == s 原地扩张时不会先擦掉输入。 */
    memmove(out + left, s, n);
    memset(out, fill, left);
    memset(out + left + n, fill, right);
    out[width] = '\0';
    return P3_CTR_OK;
}

size_t p3_center_length(size_t n, size_t width) {
    return n >= width ? n : width;
}

int p3_center_alloc(const char *s, size_t n, size_t width, char fill,
                    char **out, size_t *out_len) {
    size_t k = n >= width ? n : width;
    char *p = (char *)malloc(k + 1);     /* 精确尺寸，唯一一次堆分配 */
    if (!p) return P3_CTR_EOM;
    size_t got = 0;
    int rc = p3_center_n(s, n, width, fill, p, k + 1, &got);
    if (rc != P3_CTR_OK) {               /* 不会发生：容量精确 */
        free(p);
        return rc;
    }
    *out = p;
    if (out_len) *out_len = got;
    return P3_CTR_OK;
}

void p3_center_free(void *p) {
    free(p);
}

int p3_center_cstr(const char *s, size_t width, char fill,
                   char *out, size_t cap, size_t *out_len) {
    return p3_center_n(s, strlen(s), width, fill, out, cap, out_len);
}
