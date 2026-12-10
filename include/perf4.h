#ifndef PERF4_H
#define PERF4_H

#include <stddef.h>

/*
 * perf4: 按词反转 + 空白归一化。
 *
 * 语义（与题目一致）：
 *   - 词序倒过来，词内字符原样不动；
 *   - 连续的 ASCII 空白（' '、'\t'、'\n'、'\r'、'\v'、'\f'）压成一个 ' '；
 *   - 首尾空白整体去掉；
 *   - 空串/全空白 -> 空串。
 *
 * 字节导向：UTF-8 等多字节字符中的非空白字节原样搬运，不受影响。
 *
 * 性能策略（src/perf4.c）：
 *   1. 一次线性扫描用 SSE2/AVX 生成 whitespace 位图（每字节 1 bit，O(n/8) 暂存）；
 *   2. 从右向左按 64 位掩码字提取词段，词按输出顺序（最右词最先）直接拷入 out，
 *      词内保持正向拷贝；
 *   3. 内核不做任何逐词 malloc：小串用栈上位图，大串只申请 n/8 的位图。
 *
 * 内存：除调用方提供的 in/out 外，内核峰值暂存 <= n/8 + 固定栈；
 *      out 容量 >= n+1（归一化后长度 m <= n），所以 out+位图合计 <= 1.125n。
 */

/* 出参缓冲版：in 长度 n；out 至少 cap 字节且 cap >= n+1。
 * 返回写出的长度（不含结尾 '\0'）；参数非法或 cap 不足返回 (size_t)-1。 */
size_t p4_reverse_words(const char *in, size_t n, char *out, size_t cap);

/* 原地版：直接改写 s（逻辑长度 n；调用方需保证 s[n] 可写，即缓冲至少 n+1）。
 * 先就地压缩空白，再用“整串反转 + 逐词反转”得到词序反转。零堆分配。
 * 返回新长度。 */
size_t p4_reverse_words_inplace(char *s, size_t n);

/* 基准辅助：把 p4_reverse_words 连续跑 iters 次（同一输入、同一输出缓冲），
 * 返回总耗时（纳秒，CLOCK_MONOTONIC），并把输出校验和写入 *check。
 * 供 C bench 与 ctypes 批量计时使用，避免把每次调用的封送开销算进内核。 */
double p4_bench_reverse(const char *in, size_t n, char *out,
                        size_t iters, size_t *check);

/* 原地版基准：每次迭代前把 base 拷回 work 再跑原地反转，返回总纳秒与校验和。 */
double p4_bench_inplace(const char *base, size_t n, char *work,
                        size_t iters, size_t *check);

/* 当前编译选用的内核档位（运行时/编译期），如 "avx512bw" / "avx2" / "sse2"。 */
const char *p4_impl_tier(void);

/* 内核位图暂存字节数（n 向上取到 64 位字）。 */
size_t p4_bitmap_bytes(size_t n);

#endif /* PERF4_H */
