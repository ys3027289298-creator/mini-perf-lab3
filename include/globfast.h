#ifndef P3_GLOBFAST_H
#define P3_GLOBFAST_H

#include <stddef.h>

/*
 * globfast —— 路由表通配匹配的高性能实现。
 *
 * 语义（与逐字符回溯 oracle 完全一致，由 tests/test_globfast.c 差分保证）：
 *   '?'  恰好匹配一个任意字节；
 *   '*'  匹配任意多个字节（含零个）；连续多个 '*' 等价于一个；
 *   其余字节按字面量、区分大小写、整串匹配。
 * 空模式只匹配空串；全 '*' 模式匹配任意串（含空串）。
 *
 * 实现思路：把模式按 '*' 切成若干非星号段（段内可含 '?'），合并连续星号；
 * 无星号时退化为定长比较；首尾无星号的段直接锚定串首/串尾（一次比较即可
 * 排除绝大多数路由请求），中间段用“首字面字节 + memchr 候选 + 整段校验”
 * 按最早出现贪心放置。贪心放置对有序段是完备的：星号间隙可吸收任意长度，
 * 最早可行位置给后续段留下最大后缀。整个匹配无递归、无回溯分叉、无堆分配，
 * 最坏情况也只是线性扫描加小段比较，不会出现多星号指数爆炸。
 */

/* 一次性匹配：内部在栈上解析模式，不分配内存。
 * 是原 p3_glob_match 的加速替代（p3_glob_match 已改为转发到本实现）。 */
int p3_gf_match(const char *s, const char *pat);

/* 带显式长度的版本，避免热路径里反复 strlen。s/pat 不要求以 NUL 结尾。 */
int p3_gf_match_n(const char *s, size_t n, const char *pat, size_t m);

/* ---- 路由表服务路径：模式只编译一次，请求逐条匹配 ---- */

typedef struct p3_gf p3_gf;

/* 编译模式（复制 pat，库内一次 malloc）。成功返回 0；
 * pat 为 NULL 或内存不足返回 -1。编译后的对象用 p3_gf_free 释放。 */
int  p3_gf_compile(const char *pat, p3_gf **out);
void p3_gf_free(p3_gf *g);

/* 对已编译模式做一次请求匹配；g 为 NULL 时返回 0。 */
int  p3_gf_match_c(const p3_gf *g, const char *s, size_t n);

/* 路由表顺序扫描：routes 为已编译模式数组，按表内顺序返回第一个匹配的
 * 下标；全部不命中返回 (size_t)-1；空表/NULL 返回 (size_t)-1。
 * 整条扫描在 C 内完成，Python 服务可用一次 ctypes 调用驱动整张表。 */
size_t p3_gf_route_first(p3_gf *const *routes, size_t nroutes,
                         const char *s, size_t n);

/* ---- 基准口径（供 C 验收与 ctypes/Python 复用同一热路径） ---- */

/* 在 C 内对同一对 (s,pat) 重复 calls 次一次性匹配，返回每次平均纳秒。
 * 结果累加进校验和防止优化消除；计时只包批量循环。 */
double p3_gf_bench_oneshot(const char *s, const char *pat, size_t calls);

/* 已编译模式的批量口径。 */
double p3_gf_bench_compiled(const p3_gf *g, const char *s, size_t n, size_t calls);

/* 轮转多对输入的批量口径：npairs 对 (ss[i],ns[i],ps[i],ms[i]) 循环 repeats
 * 遍，返回每次调用平均纳秒。输入逐对不同，杜绝常量折叠/CSE 造假。 */
double p3_gf_bench_pairs(const char *const *ss, const size_t *ns,
                        const char *const *ps, const size_t *ms,
                        size_t npairs, size_t repeats);

/* 库自身版本字符串，写入验收 JSON。 */
const char *p3_gf_version(void);

#endif /* P3_GLOBFAST_H */
