/*
 * perf4: 按词反转 + 空白归一化的高性能实现。
 *
 * 算法（出参版 p4_reverse_words）：
 *   1. 扫描输入，生成 whitespace 位图：第 i 位为 1 当且仅当 in[i] 是 ASCII 空白。
 *      位图按 64 位字打包，每 64 字节输入占 8 字节暂存（n/8）。
 *   2. 从最高位的掩码字向低位遍历。每个掩码字内用 lzcnt/bsr 两次位操作定位
 *      最右侧的非空白连续段（即一个词片段），词按“最右输入词最先输出”的顺序
 *      正向拷贝到 out —— 词序反转、词内字符不动。
 *   3. 跨越 64 位字边界的长词用单个 carry 跨度合并（罕见路径，分支可预测）。
 *
 * 没有逐词 malloc / 没有词指针数组：小串位图走栈，大串只申请 n/8。
 *
 * 原地版 p4_reverse_words_inplace 用经典的“压缩空白 -> 整串反转 -> 逐词反转”，
 * 额外内存为 O(1)。
 */
#include "perf4.h"

#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>

#if defined(__SSE2__)
#include <emmintrin.h>
#endif
#if defined(__AVX2__)
#include <immintrin.h>
#endif

#define P4_STACK_WORDS 4096u  /* 32 KiB 栈上位图，覆盖 n <= 262144 */

static inline int p4_is_ws(unsigned char c) {
    /* ' ' 或 '\t'(9)..'\r'(13)：\t \n \v \f \r */
    return c == (unsigned char)' ' || (unsigned)(c - 9) <= 4u;
}

/* 最高置位位的下标（0..63，等价 bsr）；x 非 0。BMI2 下编译器用 lzcnt。 */
static inline unsigned p4_highest_bit(uint64_t x) {
    return (unsigned)(63 - __builtin_clzll(x));
}

/* 正向拷贝 n 字节；16 字节块用 SSE2，尾部用定宽整数移动（编译器内联）。
 * 返回拷贝后的目标指针（dst + n）。 */
static inline unsigned char *p4_copy_span(unsigned char *restrict dst,
                                          const unsigned char *restrict src,
                                          size_t n) {
    size_t i = 0;
#if defined(__SSE2__)
    for (; n - i >= 16; i += 16) {
        _mm_storeu_si128((__m128i *)(dst + i),
                         _mm_loadu_si128((const __m128i *)(src + i)));
    }
#endif
    size_t r = n - i;
    if (r & 8) { memcpy(dst + i, src + i, 8); i += 8; }
    if (r & 4) { memcpy(dst + i, src + i, 4); i += 4; }
    if (r & 2) { memcpy(dst + i, src + i, 2); i += 2; }
    if (r & 1) { dst[i] = src[i]; }
    return dst + n;
}

/* 生成位图。优先 AVX2（32 字节/步），否则 SSE2（16 字节/步），尾部标量。 */
static void p4_build_bitmap(const unsigned char *restrict in, size_t n,
                            uint64_t *restrict M) {
    size_t i = 0, wi = 0;
#if defined(__AVX2__)
    const __m256i sp  = _mm256_set1_epi8((char)0x20);
    const __m256i g8  = _mm256_set1_epi8((char)0x08); /* v > 8 */
    const __m256i e14 = _mm256_set1_epi8((char)0x0E); /* 14 > v  => v <= 13 */
    for (; i + 64 <= n; i += 64, wi++) {
        uint64_t m = 0;
        for (int h = 0; h < 2; h++) {
            __m256i v = _mm256_loadu_si256((const __m256i *)(in + i + (size_t)h * 32));
            __m256i eq = _mm256_cmpeq_epi8(v, sp);
            __m256i lo = _mm256_cmpgt_epi8(v, g8);
            __m256i hi = _mm256_cmpgt_epi8(e14, v);
            uint32_t bits = (uint32_t)_mm256_movemask_epi8(
                _mm256_or_si256(eq, _mm256_and_si256(lo, hi)));
            m |= (uint64_t)bits << ((size_t)h * 32);
        }
        M[wi] = m;
    }
#elif defined(__SSE2__)
    const __m128i sp  = _mm_set1_epi8((char)0x20);
    const __m128i g8  = _mm_set1_epi8((char)0x08);
    const __m128i e14 = _mm_set1_epi8((char)0x0E);
    for (; i + 64 <= n; i += 64, wi++) {
        uint64_t m = 0;
        for (int h = 0; h < 4; h++) {
            __m128i v = _mm_loadu_si128((const __m128i *)(in + i + (size_t)h * 16));
            __m128i eq = _mm_cmpeq_epi8(v, sp);
            __m128i lo = _mm_cmpgt_epi8(v, g8);
            __m128i hi = _mm_cmpgt_epi8(e14, v);
            uint32_t bits = (uint32_t)_mm_movemask_epi8(
                _mm_or_si128(eq, _mm_and_si128(lo, hi)));
            m |= (uint64_t)bits << ((size_t)h * 16);
        }
        M[wi] = m;
    }
#else
    /* 无 SIMD 兜底：清零后逐字节打包。 */
    size_t words = (n >> 6) + ((n & 63u) ? 1u : 0u);
    memset(M, 0, words * sizeof(uint64_t));
    for (; i < n; i++) {
        if (p4_is_ws(in[i])) M[i >> 6] |= UINT64_C(1) << (i & 63);
    }
    return;
#endif
    uint64_t tail = 0;
    for (size_t j = 0; i + j < n; j++) {
        if (p4_is_ws(in[i + j])) tail |= UINT64_C(1) << j;
    }
    if (i < n) M[wi++] = tail;
}

/*
 * 位图驱动的“空白位间隙”发射器。
 *
 * 把每个空白字节在位图中看成一个分隔点，按位置从右向左枚举空白位 q，
 * 则相邻两个空白位置之间的非空区间恰好是一个词：
 *   - 连续空白 -> 相邻 q 间距为 1，间隙长度 0，自动折叠成一个分隔；
 *   - 串首/串尾空白 -> 首尾出现空间隙，等价于 trim；
 *   - 间隙按从右到左枚举，即词序反转；每个词在其源区间内正向拷贝，词内字符不动。
 * 每个空白位只有一次最高位提取（单条 lzcnt 依赖链），无跨块 carry 状态。
 */
static size_t p4_emit_gaps(const unsigned char *restrict in, size_t n,
                           const uint64_t *restrict M, size_t MW,
                           unsigned char *restrict out) {
    unsigned char *o = out;
    int first = 1;
    size_t q_right = n;   /* 上一个（更靠右的）空白位；n 充当右端哨兵 */

    for (long wi = (long)MW - 1; wi >= 0; --wi) {
        size_t base = (size_t)wi * 64;
        uint64_t m = M[wi];
        if (wi == (long)MW - 1 && (n & 63u))
            m &= (UINT64_C(1) << (n & 63u)) - 1u;

        while (m) {
            unsigned r = p4_highest_bit(m);
            size_t q = base + r;
            size_t a = q + 1;
            size_t b = q_right;
            if (b > a) {
                if (!first) *o++ = (unsigned char)' ';
                first = 0;
                o = p4_copy_span(o, in + a, b - a);
            }
            q_right = q;
            m &= ~(UINT64_C(1) << r);
        }
    }

    /* 最左空白位（或串首哨兵）到串首之间的最后一个词。 */
    if (q_right > 0) {
        size_t a = 0, b = q_right;
        if (b > a) {
            if (!first) *o++ = (unsigned char)' ';
            first = 0;
            o = p4_copy_span(o, in + a, b - a);
        }
    }

    *o = 0;
    return (size_t)(o - out);
}

size_t p4_bitmap_bytes(size_t n) {
    size_t words = (n >> 6) + ((n & 63u) ? 1u : 0u);
    return words * sizeof(uint64_t);
}

__attribute__((noinline))
size_t p4_reverse_words(const char *in, size_t n, char *out, size_t cap) {
    if (in == NULL || out == NULL) return (size_t)-1;
    if (cap < n + 1) return (size_t)-1;
    if (n == 0) { out[0] = '\0'; return 0; }

    size_t MW = p4_bitmap_bytes(n) / sizeof(uint64_t);
    uint64_t stack_m[P4_STACK_WORDS];
    uint64_t *M = stack_m;
    int heap = 0;
    if (MW > P4_STACK_WORDS) {
        M = (uint64_t *)malloc(p4_bitmap_bytes(n));
        if (M == NULL) return (size_t)-1;
        heap = 1;
    }

    p4_build_bitmap((const unsigned char *)in, n, M);
    size_t len = p4_emit_gaps((const unsigned char *)in, n, M, MW,
                              (unsigned char *)out);

    if (heap) free(M);
    return len;
}

/* ---------------- 原地版 ---------------- */

static void p4_reverse_bytes_inplace(char *s, size_t n) {
    for (size_t i = 0, j = n; i < j; ++i) {
        --j;
        char t = s[i];
        s[i] = s[j];
        s[j] = t;
    }
}

__attribute__((noinline))
size_t p4_reverse_words_inplace(char *s, size_t n) {
    if (s == NULL) return (size_t)-1;

    /* 第一遍：压缩空白（就地向前 compact，写指针 <= 读指针）。 */
    size_t w = 0;
    int inword = 0;
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        if (p4_is_ws(c)) {
            if (inword) { s[w++] = ' '; inword = 0; }
        } else {
            s[w++] = (char)c;
            inword = 1;
        }
    }
    if (w > 0 && s[w - 1] == ' ') --w;
    s[w] = '\0';

    if (w < 2) return w;

    /* 第二遍：整串反转（此时每个词内部字符也被反了）。 */
    p4_reverse_bytes_inplace(s, w);

    /* 第三遍：逐词反转，把词内字符顺序恢复。 */
    size_t i = 0;
    while (i < w) {
        size_t st = i;
        while (i < w && s[i] != ' ') ++i;
        p4_reverse_bytes_inplace(s + st, i - st);
        if (i < w) ++i; /* 跳过单个空格 */
    }
    return w;
}

/* ---------------- 基准导出 ---------------- */

static double p4_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

double p4_bench_reverse(const char *in, size_t n, char *out,
                        size_t iters, size_t *check) {
    size_t acc = 0;
    double t0 = p4_now_ns();
    for (size_t k = 0; k < iters; ++k) {
        size_t r = p4_reverse_words(in, n, out, n + 1);
        acc += r;
    }
    double dt = p4_now_ns() - t0;
    if (check) *check = acc;
    return dt;
}

double p4_bench_inplace(const char *base, size_t n, char *work,
                        size_t iters, size_t *check) {
    size_t acc = 0;
    double t0 = p4_now_ns();
    for (size_t k = 0; k < iters; ++k) {
        memcpy(work, base, n);
        acc += p4_reverse_words_inplace(work, n);
    }
    double dt = p4_now_ns() - t0;
    if (check) *check = acc;
    return dt;
}

const char *p4_impl_tier(void) {
    /* 位图构建实际使用的最高 SIMD 档位；遍历位运算在 -march=native 下用 BMI2 lzcnt。 */
#if defined(__AVX2__)
    return "avx2-bmi2";
#elif defined(__SSE2__)
    return "sse2";
#else
    return "scalar";
#endif
}
