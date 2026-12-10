#ifndef SPLIT_LIMIT_H
#define SPLIT_LIMIT_H

#include <stddef.h>
#include <stdint.h>

/*
 * 限段切分（报文路径）。
 *
 * 语义与 Python 的 ``s.split(sep, max_segments - 1)`` 逐字节一致：
 *   - 按单字节分隔符切分，空段保留（连续分隔符、首尾分隔符都不吞段）；
 *   - 最多产出 max_segments 段；自然段数更多时，最后一段从第 max_segments-1
 *     个切点之后一直收到串尾，剩余的分隔符全部留在最后一段里；
 *   - max_segments == 1 时整串作为唯一一段，不扫描。
 *
 * 输出是“边界索引”而不是段拷贝：``ends[i]`` 是第 i 段在原串中的排他结束
 * 偏移；第 i 段起点为 ``i == 0 ? 0 : ends[i-1] + 1``（段间恰有一个分隔符）。
 * 调用方持有原串即可零拷贝切片，切分内核自身不做任何堆分配。
 *
 * 返回值：实际段数 k（1 <= k <= max_segments，且 k <= cap）。
 * 出错（空指针 / 零容量 / 串长超过 uint32）返回 0。
 */
size_t p3_split_limited_ends(const char *s, size_t n, unsigned char sep,
                             size_t max_segments, uint32_t *ends, size_t cap);

/* 标量参考实现（可移植，也供 C 测试直接对照）。 */
size_t p3_split_limited_ends_scalar(const char *s, size_t n, unsigned char sep,
                                    size_t max_segments, uint32_t *ends, size_t cap);

/* 旧的逐段 malloc 切分的同构参考，仅供内存/性能对照测试使用。
 * 每个段是独立 malloc 的 NUL 结尾块，返回数组长度写入 *out_n，
 * 调用方负责逐个 free 段并 free 数组。 */
char **p3_split_segmented_ref(const char *s, size_t n, unsigned char sep,
                              size_t max_segments, size_t cap, size_t *out_n);
void p3_split_segmented_ref_free(char **parts, size_t n);

/* 内核调用账本（供验收脚本核对“整串只过一次边界”）：
 * 统计公开入口被有效调用的次数与累计入参字节数。 */
void p3_split_limit_stats_reset(void);
void p3_split_limit_stats(uint64_t *calls, uint64_t *input_bytes);

#endif /* SPLIT_LIMIT_H */
