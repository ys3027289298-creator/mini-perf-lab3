/*
 * 纯 C 微基准：只测 p3_strrev 本身（不含任何 Python/封送成本）。
 * 用来证明算法是 O(n) 且单次成本极低，端到端预算主要由两次封送占用。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "perf3.h"

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

int main(void) {
    size_t sizes[] = {2000, 20000, 200000, 1000000};
    printf("%10s %12s %12s\n", "n", "best us", "ns/char");
    for (size_t k = 0; k < sizeof(sizes) / sizeof(sizes[0]); k++) {
        size_t n = sizes[k];
        char *s = malloc(n + 1);
        for (size_t i = 0; i < n; i++) s[i] = (char)('a' + (i % 26));
        s[n] = 0;
        int repeat = n >= 200000 ? 100 : (n >= 20000 ? 1000 : 20000);
        for (int w = 0; w < 50; w++) p3_strrev(s);   /* 预热 */
        double best = 1e9;
        for (int r = 0; r < repeat; r++) {
            double t0 = now_sec();
            p3_strrev(s);
            double dt = now_sec() - t0;
            if (dt < best) best = dt;
        }
        printf("%10zu %12.3f %12.3f\n", n, best * 1e6, best * 1e9 / (double)n);
        free(s);
    }
    return 0;
}
