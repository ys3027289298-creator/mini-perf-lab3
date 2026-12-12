#ifndef P3_CENTER_H
#define P3_CENTER_H

#include <stddef.h>

/*
 * 居中补字符（默认空格）—— mini-perf-lab3 性能任务交付模块。
 *
 * 任务书硬约束（五条，一条不落）：
 *   R1  n <  width 时，结果总长 == width（不多不少）；
 *   R2  左右填充数之差 <= 1；本模块约定：奇数个填充时左边多一个
 *       （left = (total+1)/2, right = total/2），即左边绝不比右边少；
 *   R3  n >  width 时原样返回输入，绝不截断；
 *   R4  width == 0 且输入为空时返回空串（n > 0 时按 R3 原样返回，
 *       与 Python str.center 的边界行为一致）；
 *   R5  一千八百万字符输出 <= 24 ms（memset/memcpy 内核，见
 *       tests/bench_center.c 的 CTRBENCH 口径）。
 *
 * 内存约定：内核热路径不做任何堆分配、没有任何静态/全局可变状态，
 * 线程安全；输入全程 const 不修改。调用方提供输出缓冲时，额外内存
 * 就是输出缓冲本身；p3_center_alloc 按“精确输出长度 + 1”分配一次。
 *
 * 重叠约定：n >= width 的等长/原样路径用 memmove，允许 out == s
 * （完全重合的原地调用）；n < width 的填充路径按“先搬中段、再填两端”
 * 的顺序写，同样允许 out == s 的原地扩张（调用方须保证缓冲容量
 * >= width + 1）；除此之外的部分重叠未定义。
 */

#define P3_CTR_OK     0   /* 成功 */
#define P3_CTR_ENOSPC 1   /* 输出缓冲容量不足（需要 k+1 字节，k 为精确输出长） */
#define P3_CTR_EOM    2   /* 堆分配失败 */

/*
 * 把 [s, s+n) 居中到宽度 width，不足处填 fill。
 *   s        输入，只读，可含内嵌 NUL（长度显式给出）；n 为字节数；
 *   out      输出缓冲；为 NULL 时只做长度计算（探路），不写内存；
 *   cap      out 指向缓冲的总字节数（含结尾 NUL 的位置）；out==NULL 时忽略；
 *   out_len  成功时写入精确输出字节数 k = max(n, width)；不为 NULL。
 * 成功时写 k 字节并在 out[k] 写 '\0'（故需要 cap >= k + 1），返回
 * P3_CTR_OK；cap 不足返回 P3_CTR_ENOSPC，且 out_len 仍给出 k，便于
 * 调用方按精确尺寸重试。
 */
int p3_center_n(const char *s, size_t n, size_t width, char fill,
                char *out, size_t cap, size_t *out_len);

/* 精确输出长度：k = max(n, width)。 */
size_t p3_center_length(size_t n, size_t width);

/*
 * 一步式精确分配：先算 k = max(n, width)，malloc(k + 1) 并居中写入，
 * *out 持有结果（NUL 结尾），*out_len = k。这是内核之外唯一的堆分配。
 * 调用方用 p3_center_free 释放。成功返回 P3_CTR_OK。
 */
int p3_center_alloc(const char *s, size_t n, size_t width, char fill,
                    char **out, size_t *out_len);
void p3_center_free(void *p);

/* NUL 结尾字符串便利入口（内部 strlen）。 */
int p3_center_cstr(const char *s, size_t width, char fill,
                   char *out, size_t cap, size_t *out_len);

#endif /* P3_CENTER_H */
