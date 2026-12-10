/* 纯 C 微基准：剥离 ctypes/Python 封送，量编码本身的裸耗时与吞吐。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "p3_fast_url.h"
#include "perf3.h"

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static unsigned char *make_data(size_t n, double escape_ratio) {
    static const unsigned char SAFE[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.~";
    static const unsigned char NEED[] =
        " !\"#$%&'()*+,/:;<=>?@[\\]^`{|}";
    unsigned char *p = malloc(n);
    srand(7);
    for (size_t i = 0; i < n; i++)
        p[i] = ((double)(rand() % 1000) / 1000.0 < escape_ratio)
                   ? NEED[rand() % (sizeof NEED - 1)]
                   : SAFE[rand() % (sizeof SAFE - 1)];
    return p;
}

static void bench(const char *name, const unsigned char *data, size_t n, int iters,
                  size_t (*fn)(const char *, size_t, char *, size_t)) {
    /* 3n+1 是理论最小；实际日志缓冲按最坏大小分配并留一个向量余量，
       这样能走最宽的向量路径（向量 store 需尾部越界余量）。 */
    size_t cap = 3 * n + 64;
    char *out = malloc(cap);
    size_t k = fn((const char *)data, n, out, cap);
    /* 预热（大块少跑，避免 malloc/计时本身拖太久） */
    int warm = n > (1u << 20) ? 3 : 200;
    for (int i = 0; i < warm; i++) fn((const char *)data, n, out, cap);
    /* 预触碰输出缓冲的全部页，排除首次写入的页错误对计时的干扰 */
    for (size_t p = 0; p < cap; p += 4096) out[p] = 0;
    double t0 = now_sec();
    for (int i = 0; i < iters; i++) fn((const char *)data, n, out, cap);
    double dt = (now_sec() - t0) / iters;
    double in_gbps = n / dt / 1e9;
    double out_gbps = k / dt / 1e9;
    printf("  %-22s %8.1f ns/call  in %6.2f GB/s  out %6.2f GB/s  (out %zu, %.2fx)\n",
           name, dt * 1e9, in_gbps, out_gbps, k, (double)k / n);
    free(out);
}

/* 旧接口对照（NUL 结尾，无内嵌 0） */
static size_t legacy_wrap(const char *s, size_t n, char *o, size_t cap) {
    (void)n;
    return p3_url_encode(s, o, cap);
}

int main(void) {
    const size_t SMALL = 4800;
    const size_t BIG = 10 * 1024 * 1024;

    for (int r = 0; r < 2; r++) {
        double ratio = r == 0 ? 0.50 : 0.15;
        printf("== 4800 字节，转义比例 %.0f%% ==\n", ratio * 100);
        unsigned char *d = make_data(SMALL, ratio);
        bench("p3_url_encode_fast", d, SMALL, 200000, p3_url_encode_fast);
        bench("legacy p3_url_encode", d, SMALL, 200000, legacy_wrap);
        free(d);
    }

    printf("== 10 MB，转义比例 15%%（上报串真实分布） ==\n");
    unsigned char *big = make_data(BIG, 0.15);
    bench("p3_url_encode_fast", big, BIG, 50, p3_url_encode_fast);
    free(big);

    printf("== 10 MB，转义比例 50%%（最坏情况） ==\n");
    big = make_data(BIG, 0.50);
    bench("p3_url_encode_fast", big, BIG, 50, p3_url_encode_fast);
    free(big);

    printf("== 全保留（纯快路径，无转义）4800 字节 ==\n");
    unsigned char *allok = make_data(SMALL, 0.0);
    bench("p3_url_encode_fast", allok, SMALL, 200000, p3_url_encode_fast);
    free(allok);
    return 0;
}
