#ifndef TOKX_H
#define TOKX_H

#include <stddef.h>
#include <stdint.h>

/*
 * tokx —— 多分隔符集合的高速切分（mini-perf-lab3 的检索链路优化版）。
 *
 * 语义（与“逐个字符判定”的参考实现完全一致）：
 *   - 分隔符是一个字节集合 delims[0..nd)；字节 c 是分隔符当且仅当
 *     c 出现在集合中（256 项位图判定，耗时与集合大小无关，修复旧
 *     p3_tokenize 里 O(n*nd) 的嵌套扫描：分隔符 2->8 不再涨 4 倍）。
 *   - 词是“极大的非分隔字节段”：连续分隔符合并，不产生空词；
 *     串首/串尾的分隔符也不产生空词。
 *   - nd == 0（分隔符集合为空）时，整串就是唯一的一个词（区间 [0,n)；
 *     n == 0 时约定为一个空词，以字面满足“空集合整串算一个词”）。
 *   - 全部按长度切分，不依赖 NUL 结尾：词内可含任意字节（含 0x00/0xff）。
 *
 * 三条 API：
 *   tkx_index  零拷贝边界索引：只写每个词在原串中的起点，不复制字节、
 *              函数内零堆分配，是“切一次”的最快原语（性能闸门用它）。
 *   tkx_pack   融合打包：一趟扫描把各词首尾相接压实进 pay（分隔符删除、
 *              连续分隔符合并），off[0..w] 是累积偏移，第 i 词为
 *              pay[off[i]..off[i+1])。输出缓冲由调用方提供。
 *   tkx_cut_blob  产品路径：把“头 + off 表 + 打包载荷”放进**一次**
 *              malloc 的自描述块，Python/外部只做一次整块读回，
 *              整串数据恒定只过两次边界（入站一次、出站整块一次）。
 *
 * 偏移一律 uint32_t：本实验室处理的串远小于 4GiB；n > UINT32_MAX
 * 或分配失败时返回错误。
 */

#define TOKX_MAGIC 0x31584B54u /* 'T' 'K' 'X' '1' (小端字节序下即 "TKX1") */
#define TOKX_VERSION 1u

/* blob 头部（24 字节，紧随其后是 uint32_t off[w+1]，再后是 payload）。 */
typedef struct tkx_blob_hdr {
    uint32_t magic;        /* TOKX_MAGIC */
    uint32_t version;       /* TOKX_VERSION */
    uint32_t n;            /* 输入串字节数 */
    uint32_t w;            /* 词数 */
    uint32_t payload_len;  /* 打包载荷有效字节数 */
    uint32_t flags;        /* 保留，当前为 0 */
} tkx_blob_hdr;

/* 把分隔符集合建成 256 项布尔位图（mask[c] = 1 当且仅当 c 是分隔符）。 */
void tkx_build_mask(unsigned char mask[256], const char *delims, size_t nd);

/* 只数词数（与 tkx_index 同语义）。sep_bytes 非 NULL 时额外写分隔符
 * 字节总数（含连续 run 里的每一个）。成功返回词数；参数非法返回 (size_t)-1。 */
size_t tkx_count_words(const char *s, size_t n, const char *delims, size_t nd,
                       size_t *sep_bytes);

/* 零拷贝词首索引：st 至少能放 cap 个 uint32。成功返回词数 w（同时
 * 写入 st[0..w-1] 为各词在原串中的起点）；cap < w 时返回 (size_t)-1
 * 且不保证内容。函数内部不做任何堆分配。 */
size_t tkx_index(const char *s, size_t n, const char *delims, size_t nd,
                uint32_t *st, size_t cap);

/* 融合打包到调用方缓冲：off 至少 cap_off 个 uint32（需要 w+1），
 * pay 至少 n 字节（payload_len <= n）。成功返回 w，并写 off[0..w]；
 * cap 不足或超长返回 (size_t)-1。 */
size_t tkx_pack(const char *s, size_t n, const char *delims, size_t nd,
               uint32_t *off, size_t cap_off, unsigned char *pay);

/* 一次分配的自描述结果块。成功返回 0，*out_blob 为块指针、*out_len 为
 * 块总字节数（可整块 marshal 读回）；失败返回 -1。用 tkx_blob_free 释放。 */
int tkx_cut_blob(const char *s, size_t n, const char *delims, size_t nd,
                 void **out_blob, size_t *out_len);
void tkx_blob_free(void *blob);

/* blob 布局访问器（b 为 tkx_cut_blob 返回的块指针）。 */
static inline const tkx_blob_hdr *tkx_blob_header(const void *b) {
    return (const tkx_blob_hdr *)b;
}
static inline const uint32_t *tkx_blob_offsets(const void *b) {
    return (const uint32_t *)((const char *)b + sizeof(tkx_blob_hdr));
}
static inline const char *tkx_blob_payload(const void *b) {
    const tkx_blob_hdr *h = tkx_blob_header(b);
    return (const char *)tkx_blob_offsets(b) + (size_t)(h->w + 1) * sizeof(uint32_t);
}

/* 实际分发到的内核名（"avx512" / "avx2" / "scalar"），供基准输出。 */
const char *tkx_impl(void);

/* 测试钩子：强制分发到指定内核（1=avx512 2=avx2 3=scalar）。
 * 生产代码不要调用；tests/test_tokx.c 用它对三条路径做逐字节对拍。 */
void tkx_test_force_impl(int impl);

#endif /* TOKX_H */
