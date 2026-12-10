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

/* ---- 空白压缩快路径（单趟扫描、零堆分配、ASCII 空白查表） ----
 * 空白集合 = \t \n \v \f \r 与空格，与 Python str.isspace() 的 ASCII 子集一致。
 * 语义：首尾空白整体去掉；内部连续空白折叠成一个空格；全空白 -> ""；无空白 -> 原样。
 * p3_ws_compress_n：长度显式，out 容量需 >= n+1（输出长度恒 <= n），返回写出长度。
 * p3_ws_compress_inplace：原地压缩，返回新长度（前向双指针，别名安全）。
 * p3_ws_stats_*：内核调用计数，供“每条串只带一次封送”的验收核对。 */
size_t p3_ws_compress_n(const char *s, size_t n, char *out, size_t cap);
size_t p3_ws_compress(const char *s, char *out, size_t cap);
size_t p3_ws_compress_inplace(char *s);
size_t p3_ws_compress_n_inplace(char *s, size_t n);
void   p3_ws_stats_reset(void);
void   p3_ws_stats_get(unsigned long long *calls,
                       unsigned long long *in_bytes,
                       unsigned long long *out_bytes);

int    p3_starts_with(const char *s, const char *prefix);
int    p3_ends_with(const char *s, const char *suffix);
long   p3_find(const char *h, const char *n);
void   p3_replace_char(char *s, int from, int to);
size_t p3_rle_encode(const char *s, char *out, size_t cap);
size_t p3_rle_decode(const char *s, char *out, size_t cap);
unsigned p3_hash_fnv(const char *s);
unsigned p3_hash_djb2(const char *s);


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
