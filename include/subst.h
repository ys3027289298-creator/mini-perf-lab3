#ifndef PERF_SUBST_H
#define PERF_SUBST_H

#include <stddef.h>
#include <stdint.h>

/*
 * 字符置换快路径（perf lab 4）
 *
 * 业务背景：日志串读入后做一次字母置换再入库，报告导出时再换一次；
 * 映射是自逆的（换两次还原），只有 A-Z / a-z 参与，其余字节原样保留。
 *
 * 所有函数都不做堆分配；n 为字节数（日志按二进制字节处理，ASCII 字母
 * 映射对 UTF-8 文本同样安全：UTF-8 多字节序列的续字节均 >= 0x80）。
 * in 与 out 允许指向同一块缓冲（就地变换）。
 */

/* 返回当前分派到的内核级别：0=标量，2=AVX2，3=AVX-512(+BW) */
int         p3_subst_level(void);
const char *p3_subst_level_name(void);
/* 是否可用 AVX-512 VBMI 通用 256 表内核 */
int         p3_subst_vbmi(void);

/* 构造标准 ROT13 映射：table[256] 为完整字节表；upper/lower 各 26 项，
 * 下标分别为 c-'A' / c-'a'。 */
void p3_subst_rot13_table(uint8_t table[256]);
void p3_subst_rot13_alphabet(uint8_t upper[26], uint8_t lower[26]);

/* 通用 256 字节置换表：out[i] = table[(unsigned char)in[i]]。
 * 若 table 恰好是“仅字母改变”的形状，内部走字母 SIMD 快路径；
 * 任意表在支持 AVX-512 VBMI 时走分块 VPERMB 内核，否则标量。 */
void p3_subst_apply(const uint8_t *in, uint8_t *out, size_t n,
                     const uint8_t table[256]);
void p3_subst_apply_inplace(uint8_t *buf, size_t n,
                            const uint8_t table[256]);

/* 字母置换专用快路径：upper[i] 是 'A'+i 的像，lower[i] 是 'a'+i 的像；
 * 非字母字节原样输出。运行时按 CPU 分派 AVX-512 / AVX2 / 标量。 */
void p3_subst_letters(const uint8_t *in, uint8_t *out, size_t n,
                      const uint8_t upper[26], const uint8_t lower[26]);
void p3_subst_letters_inplace(uint8_t *buf, size_t n,
                               const uint8_t upper[26], const uint8_t lower[26]);

#endif /* PERF_SUBST_H */
