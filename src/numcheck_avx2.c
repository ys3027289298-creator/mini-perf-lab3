/*
 * numcheck_avx2.c —— AVX2 快核（60 字符热路径 ~十纳秒量级）
 *
 * 与 src/numcheck.c 的标量快核同一语法口径；由 numcheck.c 的公共入口按
 * __builtin_cpu_supports("avx2") 运行时分发，不支持 AVX2 的机器自动回退
 * 标量实现。本文件单独以 -O3 -mavx2 编译。
 *
 * 判定仍采用“类计数 + 结构约束”，因此对任意字节（含 0x80+）都严格正确：
 * 每个 32 字节向量用无符号区间比较求出 数字/小数点/符号/非法 四类掩码，
 * movemask 成 32 位后 popcount；结构规则与 nc_is_number_n 完全一致。
 * n==60（题面串长）走“首块 + 末向量高 r 车道”的无重叠计数，恰好两条
 * 32 字节向量覆盖 60 字节，尾部不回退标量。
 */
#include <immintrin.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "numcheck.h"

/* 标量融合批量（src/numcheck.c），短缓冲回退用。 */
extern size_t nc_classify_lines_scalar(const char *buf, size_t len,
                                       uint8_t *verdicts, size_t cap,
                                       nc_stats_t *stats);

static inline uint64_t popcnt32(uint32_t x) {
    return (uint64_t)__builtin_popcount((unsigned)x);
}

/* 对一个 32 字节向量求四类 movemask（位 j 对应第 j 字节）。 */
static inline void avx_classes(__m256i v, uint32_t *d, uint32_t *o,
                              uint32_t *g, uint32_t *bad) {
    /* 无符号区间 [0x30,0x39]：每字节加 0x80 偏置后转有符号比较。 */
    __m256i bias = _mm256_set1_epi8((char)0x80);
    __m256i vb = _mm256_add_epi8(v, bias);
    __m256i lo_edge = _mm256_set1_epi8((char)(0x30 + 0x80 - 1)); /* 0xAF */
    __m256i hi_edge = _mm256_set1_epi8((char)(0x39 + 0x80 + 1)); /* 0xBA */
    __m256i cmp_lo = _mm256_cmpgt_epi8(vb, lo_edge);
    __m256i cmp_hi = _mm256_cmpgt_epi8(hi_edge, vb);
    __m256i dig = _mm256_and_si256(cmp_lo, cmp_hi);

    __m256i dot = _mm256_cmpeq_epi8(v, _mm256_set1_epi8((char)'.'));
    __m256i plus = _mm256_cmpeq_epi8(v, _mm256_set1_epi8((char)'+'));
    __m256i minus = _mm256_cmpeq_epi8(v, _mm256_set1_epi8((char)'-'));
    __m256i sign = _mm256_or_si256(plus, minus);

    __m256i allow = _mm256_or_si256(_mm256_or_si256(dig, dot), sign);
    __m256i badv = _mm256_xor_si256(allow, _mm256_set1_epi8((char)-1));

    *d = (uint32_t)_mm256_movemask_epi8(dig);
    *o = (uint32_t)_mm256_movemask_epi8(dot);
    *g = (uint32_t)_mm256_movemask_epi8(sign);
    *bad = (uint32_t)_mm256_movemask_epi8(badv);
}

/* 标量尾部（仅 n<32 或块后余尾使用），返回累计计数。 */
static inline void scalar_tail_counts(const char *s, size_t i, size_t n,
                                      uint64_t *dc, uint64_t *oc,
                                      uint64_t *sc, uint64_t *bc) {
    for (; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c >= '0' && c <= '9') (*dc)++;
        else if (c == '.') (*oc)++;
        else if (c == '+' || c == '-') (*sc)++;
        else if (c == '\r') { /* 行尾 CR，批量场景由调用方剥除；单判严格计 bad */
            (*bc)++;
        } else (*bc)++;
    }
}

static int avx_judge(const char *s, size_t n) {
    if (n == 0) return 0;

    uint64_t dc = 0, oc = 0, sc = 0, bc = 0;
    size_t full = n >> 5;          /* 完整 32 字节块数 */
    size_t rem = n & 31;

    for (size_t b = 0; b < full; b++) {
        uint32_t d, o, g, bad;
        avx_classes(_mm256_loadu_si256((const __m256i *)(s + (b << 5))),
                    &d, &o, &g, &bad);
        dc += popcnt32(d);
        oc += popcnt32(o);
        sc += popcnt32(g);
        bc += popcnt32(bad);
    }

    if (rem != 0) {
        if (full == 0) {
            /* n < 32：标量处理整条 */
            scalar_tail_counts(s, 0, n, &dc, &oc, &sc, &bc);
        } else {
            /* 末 32 字节向量（加载区间恰为 [n-32,n)，不越界）；
             * 只取高 rem 个车道 = 真正的尾部 [full*32, n)。 */
            uint32_t d, o, g, bad;
            avx_classes(_mm256_loadu_si256((const __m256i *)(s + n - 32)),
                        &d, &o, &g, &bad);
            unsigned shift = 32 - (unsigned)rem;
            dc += popcnt32(d >> shift);
            oc += popcnt32(o >> shift);
            sc += popcnt32(g >> shift);
            bc += popcnt32(bad >> shift);
        }
    }

    if (bc != 0) return 0;
    if (dc == 0) return 0;
    if (oc > 1) return 0;
    if (sc != 0) {
        if (sc != 1) return 0;
        if (s[0] != '+' && s[0] != '-') return 0;
    }
    return 1;
}

int nc_is_number_n_avx2(const char *s, size_t n) {
    return avx_judge(s, n);
}

/* 32 位掩码中 [lo, hi) 车道的位掩码（hi<=32）。 */
static inline uint32_t lane_range_mask(unsigned lo, unsigned hi) {
    uint32_t mhi = (hi == 32) ? 0xFFFFFFFFu : ((1u << hi) - 1u);
    uint32_t mlo = (lo == 0) ? 0u : ((1u << lo) - 1u);
    return mhi & ~mlo;
}

/*
 * 单遍 AVX2 批量内核：整块缓冲按 32 字节向量扫一遍，每个向量同时求出
 * 数字/小数点/符号/非法/换行 五类掩码；在向量内部按换行位切分记录，
 * 把各段类计数累加到当前行，遇到 '\n' 即定稿一条记录。每个字节只读
 * 一次（对照“标量扫行界 + 逐行再判定”要读两遍且行界扫描本身 ~13ms）。
 * 契约与 nc_classify_lines 相同：写 0/1 verdicts，stats 可 NULL。
 * 短缓冲（< 64 字节）回退标量批量，保证任意小文件正确。
 */
size_t nc_classify_lines_avx2(const char *buf, size_t len,
                               uint8_t *verdicts, size_t cap,
                               nc_stats_t *stats) {
    if (buf == NULL || cap == 0) return 0;
    if (stats != NULL) {
        nc_stats_init(stats);
        stats->total_bytes = len;
    }
    if (len < 64) {
        return nc_classify_lines_scalar(buf, len, verdicts, cap, stats);
    }

    size_t rec = 0;
    size_t valid = 0, empty = 0, max_len = 0;

    /* 当前未终结行的累加状态 */
    uint64_t a_d = 0, a_o = 0, a_g = 0, a_b = 0;
    size_t line_bytes = 0;      /* 含可能的行尾 CR */
    size_t line_start = 0;      /* 当前行首字节在 buf 中的下标 */

    #define NC_FINALIZE(cr_flag) do {                                          \
        int crv = (cr_flag);                                                    \
        size_t eff_len = line_bytes - (size_t)crv;                             \
        uint64_t bc = a_b - (uint64_t)crv;                                     \
        int first_sign = (line_start < len) &&                                  \
                         (buf[line_start] == '+' || buf[line_start] == '-');     \
        int ok = (eff_len > 0) && (a_d > 0) && (a_o <= 1) && (bc == 0) &&       \
                 (a_g == 0 || (a_g == 1 && first_sign));                        \
        if (verdicts != NULL) verdicts[rec] = (uint8_t)ok;                       \
        if (stats != NULL) {                                                     \
            stats->records++;                                                    \
            if (ok) { stats->valid++; valid++; }                                 \
            else { stats->invalid++; if (eff_len == 0) { stats->empty++; empty++; } } \
            if (eff_len > stats->max_len) stats->max_len = eff_len;              \
        } else {                                                                 \
            if (ok) valid++; else if (eff_len == 0) empty++;                     \
            if (eff_len > max_len) max_len = eff_len;                            \
        }                                                                        \
        rec++;                                                                   \
        a_d = a_o = a_g = a_b = 0;                                               \
        line_bytes = 0;                                                          \
    } while (0)

    size_t base = 0;
    for (; base + 32 <= len; base += 32) {
        if (rec >= cap) break;
        uint32_t d, o, g, bad;
        avx_classes(_mm256_loadu_si256((const __m256i *)(buf + base)),
                    &d, &o, &g, &bad);
        uint32_t nl = (uint32_t)_mm256_movemask_epi8(
            _mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i *)(buf + base)),
                              _mm256_set1_epi8((char)'\n')));
        uint32_t nb = nl;
        unsigned pos = 0; /* 本向量内当前行内容段起点车道 */
        while (nb) {
            unsigned p = (unsigned)__builtin_ctz(nb);
            nb &= nb - 1;
            /* 内容段 [pos, p)：换行车道 p 不属于内容 */
            uint32_t seg = lane_range_mask(pos, p);
            a_d += popcnt32(d & seg);
            a_o += popcnt32(o & seg);
            a_g += popcnt32(g & seg);
            a_b += popcnt32(bad & seg);
            line_bytes += (size_t)(p - pos);
            size_t nidx = base + p; /* '\n' 的绝对下标 */
            int cr = (nidx > line_start && buf[nidx - 1] == '\r');
            NC_FINALIZE(cr);
            if (rec >= cap) break;
            line_start = nidx + 1;
            pos = p + 1;
        }
        /* 向量剩余车道 [pos,32) 属于下一条未终结行 */
        if (rec < cap && pos < 32) {
            uint32_t seg = lane_range_mask(pos, 32);
            a_d += popcnt32(d & seg);
            a_o += popcnt32(o & seg);
            a_g += popcnt32(g & seg);
            a_b += popcnt32(bad & seg);
            line_bytes += (size_t)(32 - pos);
        }
    }

    /* 尾部不足 32 字节：标量按 '\n' 切段，内容字节续接当前行累加状态
     * （至多 31 字节，开销可忽略）；换行车道本身不计入内容。 */
    size_t j = base;
    while (j < len && rec < cap) {
        size_t p = j;
        while (p < len && buf[p] != '\n') {
            unsigned char c = (unsigned char)buf[p];
            if (c >= '0' && c <= '9') a_d++;
            else if (c == '.') a_o++;
            else if (c == '+' || c == '-') a_g++;
            else a_b++; /* 含可能的行尾 CR，定稿时扣除 */
            line_bytes++;
            p++;
        }
        if (p < len) {
            /* p 指向 '\n'：定稿本行（CR 可能落在向量段或尾段末字节） */
            int cr = (p > line_start && buf[p - 1] == '\r');
            NC_FINALIZE(cr);
            line_start = p + 1;
            j = p + 1;
        } else {
            j = p; /* 到缓冲末尾仍无换行，交给最后的未终结行定稿 */
        }
    }

    /* 缓冲不以 '\n' 结尾：定稿最后一条未终结行 */
    if (rec < cap && line_start < len) {
        int cr = (len > line_start && buf[len - 1] == '\r');
        NC_FINALIZE(cr);
    }

    #undef NC_FINALIZE

    if (stats != NULL) {
        stats->records = rec;
        /* valid/empty/max_len 已在宏内累加进 stats；补齐 invalid 等 */
        stats->invalid = stats->records - stats->valid;
        (void)valid; (void)empty; (void)max_len;
    } else {
        /* 无 stats 时本地计数仅用于避免未使用警告；verdict 已写数组 */
        (void)valid; (void)empty; (void)max_len;
    }
    return rec;
}
