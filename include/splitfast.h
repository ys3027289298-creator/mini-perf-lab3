#ifndef SPLITFAST_H
#define SPLITFAST_H

#include <stddef.h>
#include <stdint.h>

/*
 * splitfast —— 单字节分隔符的高速切分（mini-perf-lab3 验收版）。
 *
 * 题面旧路径的问题：p3_split 对每个段都 malloc 一块（两千段=两千次申请，
 * 块平均二十字节、互不相邻），申请次数与耗时随段数线性涨十倍，六成时间
 * 花在分配上。本模块把“扫描/建边界”和“段所有权”分开：
 *
 *   1. sf_scan_ends      最内层内核：一趟扫描把每段在原串中的排他结束
 *                       偏移写进调用方表，函数内零堆分配；x86_64 上有
 *                       AVX2 运行时分发（掩码 + ctz 展开），无 AVX2 走
 *                       紧凑标量循环。性能闸门的原始口径。
 *   2. sf_index_alloc    服务端编解码热路径产品入口：先快速计数再分配
 *                       一张精确的 uint32 边界表（全程 1 次 malloc），
 *                       段是输入串的零拷贝区间；用 sf_table_free 释放。
 *   3. sf_cut_blob       单块自描述结果：一次 malloc 装下
 *                       [头][ends[nseg]][输入串完整副本]，memcpy 整串 +
 *                       SIMD 建表；Python/外部一次整块读回，整串数据
 *                       恒定只跨两次边界（入站一次、出站整块一次）。
 *                       用 sf_blob_free 释放。
 *   4. sf_split_owned    旧契约的精确实现：每个段都是独立 malloc 的
 *                       NUL 结尾块，调用方可对任意一段 sf_seg_free
 *                       单独释放，也可 sf_segments_free 整组释放。
 *
 * 语义与 Python 的 bytes.split(sep) 逐字节一致：
 *   - 按单个字节分隔符切分；空段保留（连续分隔符、串首/串尾分隔符
 *     产生的空段一个不少）；
 *   - 长度显式传入，不依赖 NUL 结尾，段内可含任意字节（含 0x00）；
 *   - n == 0 时返回恰好一个空段。
 *
 * 偏移一律 uint32_t：本实验室处理的串远小于 4GiB；n > UINT32_MAX
 * 或分配失败返回 -1 / (size_t)-1。
 */

#define SF_MAGIC   0x21314653u /* 小端内存即 "SF1!" */
#define SF_VERSION 1u

/* blob 头部（24 字节）。其后紧跟 uint32_t ends[nseg]（每段在 blob 内
 * 数据副本中的排他结束偏移，语义同 sf_scan_ends），再后是 n 字节的
 * 输入串完整副本 data。第 i 段为
 *   data[start_i .. ends[i])，start_i = i==0 ? 0 : ends[i-1] + 1。 */
typedef struct sf_blob_hdr {
    uint32_t magic;
    uint32_t version;
    uint32_t n;            /* 输入串字节数（= data 长度） */
    uint32_t nseg;         /* 段数 */
    uint32_t ends_count;   /* 边界表项数 = nseg */
    uint32_t data_len;     /* 数据副本字节数 = n */
} sf_blob_hdr;

/* 当前进程实际分发到的扫描内核："avx2" 或 "scalar"（供健康检查/报告）。 */
const char *sf_impl_name(void);

/* 统计账本：记录 sf_cut_blob / sf_index_alloc 两个产品入口的有效调用
 * 次数与累计入参字节、累计结果字节，供“整串只过两次封送”核对。 */
void sf_stats_reset(void);
void sf_stats_get(uint64_t *calls, uint64_t *input_bytes, uint64_t *result_bytes);

/* 段数 = 分隔符字节数 + 1（n==0 时为 1）。 */
size_t sf_count_segments(const char *s, size_t n, unsigned char sep);

/* 零分配扫描：把每段在原串中的【排他结束偏移】写入 ends[0..nseg-1]
 * （第 i 段起点为 i==0 ? 0 : ends[i-1] + 1）。cap 为 ends 容量；
 * 表不够或 n 超 uint32 范围返回 (size_t)-1。 */
size_t sf_scan_ends(const char *s, size_t n, unsigned char sep,
                    uint32_t *ends, size_t cap);

/* 产品 blob 路径。成功返回 0，*out_blob 为块指针、*out_len 为块总长；
 * 失败返回 -1。用 sf_blob_free 释放。 */
int sf_cut_blob(const char *s, size_t n, unsigned char sep,
                void **out_blob, size_t *out_len);
void sf_blob_free(void *blob);

static inline const sf_blob_hdr *sf_blob_header(const void *b) {
    return (const sf_blob_hdr *)b;
}
static inline const uint32_t *sf_blob_ends(const void *b) {
    return (const uint32_t *)((const char *)b + sizeof(sf_blob_hdr));
}
static inline const char *sf_blob_data(const void *b) {
    return (const char *)b + sizeof(sf_blob_hdr)
         + (size_t)sf_blob_header(b)->ends_count * sizeof(uint32_t);
}

/* 边界索引产品路径：返回一张 malloc 的 ends 表（含义同 sf_scan_ends），
 * *out_ends / *out_n 回传；成功 0，失败 -1。用 sf_table_free 释放。 */
int sf_index_alloc(const char *s, size_t n, unsigned char sep,
                    uint32_t **out_ends, size_t *out_n);
void sf_table_free(uint32_t *ends);

/* 逐段独立所有权路径：*out 为长度 *out_n 的 char* 数组，每个元素都是
 * 独立 malloc(len+1) 的 NUL 结尾段。成功 0；参数错或分配失败 -1
 * （失败时已分配的资源全部回收）。 */
int sf_split_owned(const char *s, size_t n, unsigned char sep,
                    char ***out, size_t *out_n);

/* 单独释放某一段（指针必须来自 sf_split_owned 的数组元素）。 */
void sf_seg_free(char *seg);

/* 释放整组：逐个 free 段（NULL 安全）再 free 数组。 */
void sf_segments_free(char **parts, size_t n);

#endif /* SPLITFAST_H */
