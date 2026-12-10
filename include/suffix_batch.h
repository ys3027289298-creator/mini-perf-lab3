#ifndef SUFFIX_BATCH_H
#define SUFFIX_BATCH_H

#include <stddef.h>
#include <stdint.h>

/*
 * 后缀判定快速路径（perf-lab3 后缀路由专项）。
 *
 * 与仓库原有 p3_ends_with(const char*, const char*) 的区别：
 *   - 长度由调用方显式给出，内核绝不扫描整个串找 '\0'
 *     （旧实现内部 p3_strlen(s) 是 O(串长)，串长 8k->160k 耗时涨 20 倍）；
 *   - 只比较末尾 slen 个字节，复杂度 O(slen)，与 haystack 总长无关；
 *   - 后缀长于串（slen > hlen）一律返回 0；空后缀返回 1（与 Python
 *     str.endswith("") 的语义一致）。
 */
int p3_ends_with_len(const char *hay, size_t hlen,
                     const char *suffix, size_t slen);

/* 内核名/实现口径，供 /api/health 与报告展示 */
const char *p3_ew_kernel_name(void);

/*
 * 整批打包 ABI：一次 C 调用处理整批判定。
 *
 * req 线格式（小端，所有长度 uint32）：
 *   uint32_t count;
 *   对每条记录依次：
 *     uint32_t hlen; uint32_t slen;
 *     char     hay[hlen];
 *     char     suffix[slen];
 *
 * results 指向至少 count 字节的缓冲，逐记录写入 1（是后缀）/0（不是）。
 * out_cap < count 时只写 out_cap 条。返回值为全批匹配条数（不超过 count）。
 * 线格式越界（截断/长度撒谎）时，遇到坏记录即停止并返回已处理匹配数，
 * 不会越界读；Python 绑定在打包时保证格式合法。
 */
size_t p3_ew_batch_packed(const void *req, size_t req_len,
                          uint8_t *results, size_t out_cap);

#endif /* SUFFIX_BATCH_H */
