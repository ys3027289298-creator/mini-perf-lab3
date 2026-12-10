#ifndef P3_UPPER_H
#define P3_UPPER_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * p3_upper —— 服务端编解码路径上的大写快内核（perf lab 3 性能任务）。
 *
 * 语义契约（与仓库原始 p3_toupper_all 在 C locale 下逐字符一致）：
 *   对每个字节 c，若 'a' <= c <= 'z' 则减去 0x20 变成对应大写；
 *   其余所有字节（大写字母、数字、标点、空格、>=0x80 的 UTF-8 续字节）
 *   原样保留。长度不随转换变化，因此不存在 expand 情形（如 ß -> SS）。
 *
 * 内存口径：内核只读写调用方提供的缓冲，自身不调用任何 malloc/calloc/
 * realloc/free，临时状态全部在寄存器/栈上。
 *
 * 内核档位：运行时按 CPU 特性分派 avx512 -> avx2 -> scalar，
 * 可用 p3_upper_set_core() 强制档位（验收用），p3_upper_core() 查实际档位。
 */

/* 单段原地转换，n 为字节数（不要求 NUL 结尾）。 */
void   p3_upper_inplace(char *s, size_t n);

/* 把 src[0..n) 转换后写入 dst（dst 容量 cap，需 >= n+1，写 NUL 结尾）。
 * 成功返回 n；cap 不足或参数非法返回 (size_t)-1。零堆分配。 */
size_t p3_upper_into(const char *src, size_t n, char *dst, size_t cap);

/* 批量原地转换：k 段，第 i 段为 ptrs[i] 起 lens[i] 字节。
 * 整批只发起一次内核遍历入口；返回所有段的字节总数。零堆分配。 */
size_t p3_upper_batch(const char *const *ptrs, const size_t *lens, size_t k);

/* 连续打包块批量转换：blob 内第 i 段为 [offs[i], offs[i]+lens[i])，
 * 各段互不重叠（可相邻）。一次调用转完 k 段，返回字节总数。零堆分配。 */
size_t p3_upper_batch_packed(char *blob, const size_t *offs,
                             const size_t *lens, size_t k);

/* 强制内核档位："auto"/NULL、"scalar"、"avx2"、"avx512"。
 * 请求的档位在当前 CPU 不支持时回退到自动分派。返回实际档位名。 */
const char *p3_upper_set_core(const char *name);
const char *p3_upper_core(void);

/* 逐字节参考规则（标量语义），供测试与外部差分使用。 */
unsigned char p3_upper_byte(unsigned char c);

/* 内核账本：供验收核对“一批一次调用、每串字节数”。
 * 计数器在进程内累计，p3_upper_stats_reset 清零。 */
typedef struct p3_upper_stats {
    unsigned long long single_calls;   /* p3_upper_inplace / p3_upper_into 次数 */
    unsigned long long batch_calls;    /* p3_upper_batch 次数 */
    unsigned long long packed_calls;   /* p3_upper_batch_packed 次数 */
    unsigned long long strings;        /* 批量中累计的段数 */
    unsigned long long chars;          /* 累计处理字节数 */
} p3_upper_stats;

void p3_upper_stats_reset(void);
void p3_upper_stats_get(p3_upper_stats *out);

#ifdef __cplusplus
}
#endif

#endif /* P3_UPPER_H */
