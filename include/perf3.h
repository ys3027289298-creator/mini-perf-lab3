#ifndef PERF3_H
#define PERF3_H
#include <stddef.h>

size_t p3_strlen(const char *s);
int    p3_strcmp(const char *a, const char *b);
void   p3_strcpy(char *dst, const char *src);
void   p3_strrev(char *s);
int    p3_strchr(const char *s, int c);
size_t p3_count_char(const char *s, int c);
void   p3_toupper_all(char *s);
void   p3_trim(char *s);

size_t p3_split(const char *s, char sep, char **out, size_t cap);
size_t p3_join(char **parts, size_t n, char sep, char *out, size_t cap);
size_t p3_count_words(const char *s);
void   p3_normalize_space(char *s);

int    p3_starts_with(const char *s, const char *prefix);
int    p3_ends_with(const char *s, const char *suffix);
long   p3_find(const char *h, const char *n);
void   p3_replace_char(char *s, int from, int to);
size_t p3_rle_encode(const char *s, char *out, size_t cap);
size_t p3_rle_decode(const char *s, char *out, size_t cap);
unsigned p3_hash_fnv(const char *s);
unsigned p3_hash_djb2(const char *s);

/* ---- 长串单遍哈希（服务端索引路径）----
 * FNV-1a 32 位，与 p3_hash_fnv 逐字节等价；空串返回偏移基值
 * P3_FNV1A_OFFSET_BASIS_32（2166136261）。长度由调用方显式给出，
 * 核心只扫描 data[0..n) 一遍：不做 strlen 预扫、不申请堆内存。 */
#define P3_FNV1A_OFFSET_BASIS_32 2166136261u
#define P3_FNV1A_PRIME_32        16777619u

unsigned p3_hash_fnv_len(const void *data, size_t n);

/* 批量 FNV-1a：一次调用处理 n 条串（ptrs[i]/lens[i]），结果写入 out[i]。
 * 整批只过一次 FFI；每条串恰好扫描一遍，函数内零堆分配。n 可为 0。 */
void p3_hash_fnv_batch(const char *const *ptrs, const size_t *lens,
                       unsigned *out, size_t n);


/* ---- 第二批：大小写与对齐 ---- */
void p3_tolower_all(char *s);
void p3_capitalize(char *s);
void p3_title_case(char *s);
int  p3_casecmp(const char *a, const char *b);
size_t p3_pad_left(char *s, size_t width, char fill);
size_t p3_pad_right(char *s, size_t width, char fill);
size_t p3_center(char *s, size_t width, char fill);

/* ---- 第二批：匹配 ---- */
int    p3_glob_match(const char *s, const char *pat);
size_t p3_wildcard_count(const char *pat);
size_t p3_prefix_len(const char *a, const char *b);
size_t p3_levenshtein(const char *a, const char *b);
size_t p3_hamming(const char *a, const char *b);

/* ---- 第二批：切分变体 ---- */
size_t p3_split_n(const char *s, char sep, char **out, size_t cap, size_t max);
size_t p3_split_lines(const char *s, char **out, size_t cap);
size_t p3_split_ws(const char *s, char **out, size_t cap);
size_t p3_tokenize(const char *s, const char *delims, char **out, size_t cap);

/* ---- 第二批：频率 ---- */
size_t p3_char_freq(const char *s, unsigned *freq);
size_t p3_word_freq(const char *s, char words[][32], unsigned *freq, size_t cap);

/* ---- 第二批：转义与编码 ---- */
size_t p3_escape_html(const char *s, char *out, size_t cap);
size_t p3_unescape_html(const char *s, char *out, size_t cap);
size_t p3_url_encode(const char *s, char *out, size_t cap);
size_t p3_url_decode(const char *s, char *out, size_t cap);
void   p3_rot13(char *s);
size_t p3_b64_encode_str(const char *s, char *out, size_t cap);

/* ---- 第二批：判定 ---- */
int p3_is_number(const char *s);
int p3_is_alpha(const char *s);
int p3_is_upper(const char *s);
int p3_is_lower(const char *s);

/* ---- 第二批：前后缀与重复 ---- */
int    p3_strip_prefix(char *s, const char *prefix);
int    p3_strip_suffix(char *s, const char *suffix);
size_t p3_repeat(const char *s, size_t times, char *out, size_t cap);
size_t p3_reverse_words(char *s);

/* ---- 第二批：缓冲操作 ---- */
size_t p3_append(char *dst, size_t cap, const char *src);
size_t p3_insert(char *dst, size_t cap, size_t at, const char *src);
size_t p3_erase(char *s, size_t at, size_t len);
size_t p3_replace_all(char *s, size_t cap, const char *from, const char *to);

#endif
