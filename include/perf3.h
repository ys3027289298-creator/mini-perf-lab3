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

#endif
