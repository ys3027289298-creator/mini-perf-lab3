/*
 * suffix_batch.c —— 后缀判定快速路径（perf-lab3 后缀路由专项）
 *
 * 题面症状：旧 p3_ends_with() 内部先 p3_strlen(s) 全串扫描求长度，
 * 串长 8000 -> 160000（20 倍）时耗时正好涨 20 倍；Python 侧逐条
 * encode + ctypes 调用，一万次判定一万次封送，九成时间耗在封送上。
 *
 * 本文件给出：
 *   1. p3_ends_with_len：长度显式传入、只比末尾的 O(suffix) 内核；
 *   2. p3_ew_batch_packed：单块线格式请求、单块结果的整批 ABI，
 *      一万条记录只做一次 C 调用（Python 侧对应两次封送：
 *      输入缓冲交入 + 结果缓冲交回）。
 */
#include "suffix_batch.h"

#include <string.h>

const char *p3_ew_kernel_name(void) {
    return "tail-memcmp-len";
}

int p3_ends_with_len(const char *hay, size_t hlen,
                     const char *suffix, size_t slen) {
    if (slen > hlen) return 0;          /* 后缀比串还长：假 */
    if (slen == 0) return 1;           /* 空后缀：真（与 endswith("") 一致） */
    /* 只触碰末尾 slen 字节；memcmp 是 libc 优化比较，短后缀也走紧凑路径。 */
    return memcmp(hay + hlen - slen, suffix, slen) == 0;
}

static uint32_t load_le32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

size_t p3_ew_batch_packed(const void *req, size_t req_len,
                          uint8_t *results, size_t out_cap) {
    const uint8_t *p = (const uint8_t *)req;
    const uint8_t *end = p + req_len;
    size_t matched = 0;

    if (req_len < 4 || results == NULL) return 0;
    uint32_t count = load_le32(p);
    p += 4;

    for (uint32_t i = 0; i < count; i++) {
        if (i < out_cap) results[i] = 0;
        if ((size_t)(end - p) < 8) break;            /* 头部截断 */
        uint32_t hlen = load_le32(p);
        uint32_t slen = load_le32(p + 4);
        p += 8;
        size_t need = (size_t)hlen + (size_t)slen;
        if ((size_t)(end - p) < need) break;         /* 记录体截断/长度撒谎 */

        const char *hay = (const char *)p;
        const char *suf = (const char *)(p + hlen);
        int ok = p3_ends_with_len(hay, hlen, suf, slen);
        if (i < out_cap) results[i] = (uint8_t)ok;
        matched += (size_t)ok;
        p += need;
    }
    return matched;
}
