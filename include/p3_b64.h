/*
 * p3_b64 系列：标准 Base64（RFC 4648，带 '=' 填充）的高性能实现。
 *
 * 与库里的 p3_b64_encode_str 的关系：
 *   - p3_b64_encode_str 是 C 字符串接口，遇到内嵌 NUL 会提前截断，保留原语义；
 *   - 本文件提供按「字节 + 长度」处理的接口，供导出表这类可能含任意字节的
 *     数据使用，并从 Python 扩展调用。
 *
 * 核心与 python/_p3b64.c 里的一份 SIMD 内核共用同一套常量与算法；
 * 输出长度恒为 4*ceil(n/3)，恒为 4 的倍数，末尾 '=' 数为 (3 - n % 3) % 3。
 */
#ifndef P3_B64_H
#define P3_B64_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * 编码 n 字节到 out，容量为 cap（含结尾 NUL）。返回写入的字符数，不含 NUL。
 * 容量不足时只输出能完整容纳的 4 字符组，返回实际写入长度；结果仍是 4 的倍数，
 * 但可能不是完整的 Base64（与库内其他编码函数「截断」语义一致）。
 * 成功容纳完整结果时 out 以 NUL 结尾。
 */
size_t p3_b64_encode_bytes(const void *src, size_t n, char *out, size_t cap);

/* 上述接口所需的输出容量（不含 NUL）。n 极大时也不溢出。 */
size_t p3_b64_encode_bound(size_t n);

/*
 * 解码 n 个字符到 out，容量为 cap。返回写入的字节数。
 * 接受标准字母表（RFC 4648），忽略空白；非法字符、填充位置不对或长度
 * 不合法时返回 (size_t)-1。成功且 cap > k 时 out 以 NUL 结尾。
 */
size_t p3_b64_decode_bytes(const char *src, size_t n, void *out, size_t cap);

/* 本机选中的内核名："avx512" / "avx2" / "scalar"。 */
const char *p3_b64_impl(void);

#ifdef __cplusplus
}
#endif

#endif /* P3_B64_H */
