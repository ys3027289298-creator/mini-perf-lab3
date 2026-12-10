/*
 * p3_hash_fnv_len 纯 C 档位微基准：只测哈希核心本身，不含 Python/ctypes。
 * 档位 1..100 MiB 逐档放大，min-of-N + 预热，打印 ns/byte 与线性预算判定。
 *
 * 锚点（任务 R2/R3）：
 *   1 MiB   best <= 1.5 ms
 *   100 MiB best <= 150 ms
 * 中间档按 1.5 ms / MiB 线性预算（O(n) 算法的自然上界）。
 * 退出码非 0 表示有档位超预算。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "perf3.h"

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}

int main(void) {
    setbuf(stdout, NULL);
    const size_t mib = 1024u * 1024u;
    const size_t sizes_mib[] = {1, 2, 5, 10, 20, 50, 100};
    const double budget_per_mib_ms = 1.5;

    int all_ok = 1;
    printf("%8s %12s %12s %12s %8s\n", "MiB", "best ms", "median ms", "ns/byte", "verdict");
    for (size_t k = 0; k < sizeof(sizes_mib) / sizeof(sizes_mib[0]); k++) {
        size_t mibs = sizes_mib[k];
        size_t n = mibs * mib;
        unsigned char *s = (unsigned char *)malloc(n);
        if (!s) { printf("malloc %zu failed\n", n); return 2; }
        for (size_t i = 0; i < n; i++) s[i] = (unsigned char)((i * 131u + 17u) & 0xFFu);

        int warm = mibs >= 50 ? 2 : 3;
        for (int w = 0; w < warm; w++) (void)p3_hash_fnv_len(s, n);

        int repeat = mibs >= 50 ? 5 : (mibs >= 10 ? 10 : 20);
        double samples[64];
        if (repeat > 64) repeat = 64;
        for (int r = 0; r < repeat; r++) {
            double t0 = now_ms();
            volatile unsigned h = p3_hash_fnv_len(s, n);
            double dt = now_ms() - t0;
            samples[r] = dt;
            (void)h;
        }
        /* 简单选择排序取 min 与中位 */
        for (int i = 0; i < repeat; i++)
            for (int j = i + 1; j < repeat; j++)
                if (samples[j] < samples[i]) { double t = samples[i]; samples[i] = samples[j]; samples[j] = t; }
        double best = samples[0];
        double median = samples[repeat / 2];
        double ns_per_byte = best * 1e6 / (double)n;
        double budget = budget_per_mib_ms * (double)mibs;
        int ok = best <= budget;
        if (mibs == 1) ok &= (best <= 1.5);
        if (mibs == 100) ok &= (best <= 150.0);
        all_ok &= ok;
        printf("%8zu %12.3f %12.3f %12.3f %8s\n",
               mibs, best, median, ns_per_byte, ok ? "PASS" : "FAIL");
        free(s);
    }
    printf("\n%s（纯 C 核心，min-of-N）\n", all_ok ? "ALL PASS" : "SOME FAILURE");
    return all_ok ? 0 : 1;
}
