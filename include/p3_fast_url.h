#ifndef P3_FAST_URL_H
#define P3_FAST_URL_H
#include <stddef.h>
#include <stdint.h>

/*
 * 长度显式的快速百分号编码 / 解码。
 * 保留字符（RFC3986 unreserved）：A-Z a-z 0-9 - _ . ~，原样输出；
 * 其余每个字节输出 %XX（大写两位十六进制）。输入允许内嵌 NUL。
 *
 * 返回值：输出的字节数（不含结尾 NUL）。out 容量够时在末尾写 NUL；
 * 容量不足时按旧约定截断并返回“本应写出”的长度 k（cap>0 时 out[cap-1]=0）。
 */
size_t p3_url_encode_fast(const char *src, size_t n, char *out, size_t cap);
size_t p3_url_decode_fast(const char *src, size_t n, char *out, size_t cap);

/* 编码 n 字节所需的输出长度（不含结尾 NUL）。 */
size_t p3_url_encoded_len(const char *src, size_t n);

#endif
