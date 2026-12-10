/*
 * upper_legacy.c —— 任务前基线的逐字副本，只给验收 A/B 对照使用，
 * 不参与产品路径，也不链入 libperf3.so。
 *
 * 复刻 base sha bb1acbd 中 src/perf3.c 的 p3_toupper_all 内层转换循环
 * （glibc C locale 的 toupper 逐字节表查；外层 p3_strlen 由计时口径
 * 按长度接口对齐，见 tests/test_upper.c / tests/bench_upper_c.c）。
 */
#include <ctype.h>
#include <stddef.h>

void p3_upper_legacy_inplace(char *s, size_t n) {
    for (size_t i = 0; i < n; i++) {
        s[i] = (char)toupper((unsigned char)s[i]);
    }
}
