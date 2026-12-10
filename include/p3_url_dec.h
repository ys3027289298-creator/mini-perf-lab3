#ifndef P3_URL_DEC_H
#define P3_URL_DEC_H

#include <stddef.h>

/*
 * 严格百分号（URL）解码 —— mini-perf-lab3 性能任务交付模块。
 *
 * 语义（任务书硬约束）：
 *   - 只接受 RFC3986 形式的 %HH：'%' 后必须紧跟两个十六进制字符
 *     （0-9 / A-F / a-f）；
 *   - 含非十六进制字符、'%' 落单或后面只有一个字符，一律返回失败；
 *   - 输入缓冲只读，函数绝不修改 s 指向的内容；长度显式给出，
 *     允许输入内嵌 NUL 与任意字节；
 *   - 成功时输出与“原始串”逐字节一致（%HH 还原为那个字节，其余原样）。
 *
 * 内存约定：内核热路径不做任何堆分配，唯一静态数据是一张 128 字节
 * 查表。调用方提供输出缓冲时，额外内存就是输出缓冲本身；
 * p3_url_dec_alloc 会按“精确输出长度 + 1”分配一次，避免旧实现
 * 按输入长度开缓冲导致的 ~100% 额外占用。
 */

#define P3_URD_OK     0   /* 成功 */
#define P3_URD_EINVAL 1   /* 非法百分号转义 / 不成对的 '%' */
#define P3_URD_ENOSPC 2   /* 输出缓冲容量不足 */
#define P3_URD_EOM    3   /* 堆分配失败 */

/*
 * 严格解码 n 字节 [s, s+n)。
 *   out      输出缓冲；为 NULL 时只做校验与长度计算（探路），不写内存；
 *   cap      out 指向缓冲的总字节数（含结尾 NUL）；out==NULL 时忽略；
 *   out_len  成功时写入（或应当写入）的精确输出字节数，不为 NULL；
 *            失败时为出错前已落定的前缀长度（EINVAL）或已写字节数。
 * 成功且 out 非 NULL、cap > 0、k < cap 时，在 out[k] 写 '\0'。
 * 返回 P3_URD_* 状态码。
 */
int p3_url_dec_decode(const char *s, size_t n, char *out, size_t cap, size_t *out_len);

/* 只校验并返回精确输出长度；非法输入返回 (size_t)-1。 */
size_t p3_url_dec_length(const char *s, size_t n);

/*
 * 一步式精确分配：内部先探路得到 k，再 malloc(k+1) 并解码，
 * *out 持有结果（NUL 结尾），*out_len = k。调用方用 p3_url_dec_free 释放。
 * 成功返回 P3_URD_OK；非法转义返回 P3_URD_EINVAL（不分配）。
 */
int p3_url_dec_alloc(const char *s, size_t n, char **out, size_t *out_len);
void p3_url_dec_free(void *p);

/* NUL 结尾字符串便利入口（内部 strlen）。 */
int p3_url_dec_decode_cstr(const char *s, char *out, size_t cap, size_t *out_len);

/*
 * 仓库风格的 size_t 包装（与既有 p3_url_decode 同风格，便于对照）：
 * 成功返回输出字节数；非法返回 P3_URL_DEC_ERR_INVALID（(size_t)-1）；
 * 容量不足返回 P3_URL_DEC_ERR_NOSPACE（(size_t)-2）。
 * 与 p3_url_dec_decode 不同，本包装不保证 NUL 结尾（沿用旧接口约定：
 * cap>0 时在 out[min(k,cap-1)] 写 NUL）。
 */
#define P3_URL_DEC_ERR_INVALID ((size_t)-1)
#define P3_URL_DEC_ERR_NOSPACE ((size_t)-2)
size_t p3_url_decode_strict_n(const char *s, size_t n, char *out, size_t cap);
size_t p3_url_decode_strict(const char *s, char *out, size_t cap);

#endif /* P3_URL_DEC_H */
