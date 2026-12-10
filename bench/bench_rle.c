/* RLE 纯 C 微基准：旧文本 RLE 对照 + 新二进制 RLE 的编/解码耗时与带宽。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "perf3.h"

static double now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

static unsigned char *make_data(size_t n, int shape) {
    unsigned char *p = malloc(n ? n : 1);
    for (size_t i = 0; i < n; i++) {
        switch (shape) {
        case 0: p[i] = 'a'; break;                                  /* 全相同 */
        case 1: p[i] = (unsigned char)(i & 0xff); break;            /* 全不同 */
        default: p[i] = (unsigned char)((i / 8) & 0xff); break;     /* 混合：8 连 */
        }
    }
    return p;
}

static int cmp_double(const void *a, const void *b) {
    double x = *(const double *)a, y = *(const double *)b;
    return (x > y) - (x < y);
}

/* 多轮计时取中位数，压低调度噪声 */
static double median_us(void (*fn)(const unsigned char *, size_t, unsigned char *, size_t),
                        const unsigned char *in, size_t n, unsigned char *out, size_t cap,
                        int reps) {
    double *samples = malloc((size_t)reps * sizeof *samples);
    for (int r = 0; r < reps; r++) {
        double t0 = now_us();
        fn(in, n, out, cap);
        samples[r] = now_us() - t0;
    }
    qsort(samples, reps, sizeof *samples, cmp_double);
    double med = samples[reps / 2];
    free(samples);
    return med;
}

static void bench_new(const char *tag, size_t n, int shape, int reps) {
    unsigned char *in = make_data(n, shape);
    size_t cap = p3_rle_bin_maxlen(n);
    unsigned char *enc = malloc(cap);
    unsigned char *dec = malloc(n ? n : 1);

    /* 正确性 + 压后长度 */
    size_t en = p3_rle_encode_bin(in, n, enc, cap);
    size_t dn = p3_rle_decode_bin(enc, en, dec, n);
    int ok = (dn == n) && (n == 0 || memcmp(dec, in, n) == 0);

    double enc_us = median_us(p3_rle_encode_bin, in, n, enc, cap, reps);
    double dec_us = median_us(p3_rle_decode_bin, enc, en, dec, n, reps);

    printf("  new %-14s n=%8zu  enc %9.3f us (%7.2f GB/s)  "
           "dec %9.3f us  out=%8zu (%.3fx)  roundtrip=%s  membound=%.4fx\n",
           tag, n, enc_us, n / enc_us / 1000.0, dec_us, en,
           n ? (double)en / n : 0.0, ok ? "OK" : "BAD",
           n ? (double)cap / n : 0.0);
    free(in); free(enc); free(dec);
}

static void bench_old(size_t n, int reps) {
    unsigned char *in = make_data(n, 0);
    size_t cap = 32 + n / 2;  /* 全相同：文本 RLE 只有数字+1 字节 */
    char *enc = malloc(cap);
    double *samples = malloc((size_t)reps * sizeof *samples);
    for (int r = 0; r < reps; r++) {
        double t0 = now_us();
        p3_rle_encode((const char *)in, enc, cap);
        samples[r] = now_us() - t0;
    }
    qsort(samples, reps, sizeof *samples, cmp_double);
    double us = samples[reps / 2];
    free(samples);
    printf("  old text-rle    n=%8zu  enc %9.3f us  out=%s\n",
           n, us, enc);
    free(in); free(enc);
}

int main(void) {
    setbuf(stdout, NULL);
    puts("== 旧文本 RLE（全相同数据，C 侧） ==");
    bench_old(2400, 20000);
    bench_old(48000, 5000);

    puts("== 新二进制 RLE ==");
    /* 指标 2：2400B 压一次 <= 2us */
    bench_new("same-2400", 2400, 0, 50000);
    bench_new("same-48000", 48000, 0, 10000);
    /* 指标 3：1MB <= 600us；指标 6/7：全不同要变长且 <= 1.5x */
    bench_new("distinct-1MB", 1 << 20, 1, 200);
    bench_new("same-1MB", 1 << 20, 0, 200);
    bench_new("mixed-1MB", 1 << 20, 2, 200);
    bench_new("empty", 0, 0, 100000);
    bench_new("one-byte", 1, 0, 100000);
    return 0;
}
