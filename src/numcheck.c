/*
 * numcheck.c —— 上报串数字判定快核
 *
 * 设计要点：
 *  - 判定口径与 src/perf3.c 的 p3_is_number 相同（可选首字符正负号、
 *    至多一个小数点、至少一个数字、其余字节必须是数字/小数点/符号）；
 *  - 热路径单遍扫描、直接区间比较，不调用 strlen / ctype / malloc；
 *  - 批量入口 nc_classify_lines_ex 在一次 C 调用内完成整份上报文本的
 *    分行 + 判定 + 统计，避免 Python 逐条 ctypes 封送（那条路径单次
 *    边界开销就有 ~200ns，不可能满足 20ns/条 的判定预算）。
 */
#include "numcheck.h"

#include <string.h>

void nc_stats_init(nc_stats_t *st) {
    if (st != NULL) memset(st, 0, sizeof(*st));
}

static inline int nc_is_digit(unsigned char c) {
    return c >= '0' && c <= '9';
}

static inline int nc_is_letter(unsigned char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static inline int nc_is_space(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' ||
           c == '\v' || c == '\f';
}

/* AVX2 快核（src/numcheck_avx2.c，-mavx2 单独编译）；不支持时回退本文件标量。 */
extern int nc_is_number_n_avx2(const char *s, size_t n);
extern size_t nc_classify_lines_avx2(const char *buf, size_t len,
                                     uint8_t *verdicts, size_t cap,
                                     nc_stats_t *stats);

static int nc_cpu_has_avx2(void) {
    return __builtin_cpu_supports("avx2");
}

/* 纯判定热核（标量参考实现）：长度显式，单趟，零分配。 */
int nc_is_number_n_scalar(const char *s, size_t n) {
    if (n == 0) return 0;
    size_t i = 0;
    if (s[0] == '+' || s[0] == '-') {
        i = 1;
        if (n == 1) return 0; /* 只有符号，没有数字 */
    }
    int dots = 0;
    int digits = 0;
    for (; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (nc_is_digit(c)) {
            digits = 1;
        } else if (c == '.') {
            if (dots) return 0;
            dots = 1;
        } else {
            return 0;
        }
    }
    return digits;
}

/* 公共入口：AVX2 可用走 SIMD 快核（60 字符 ~十纳秒），否则标量。 */
int nc_is_number_n(const char *s, size_t n) {
    return nc_cpu_has_avx2() ? nc_is_number_n_avx2(s, n)
                             : nc_is_number_n_scalar(s, n);
}

int nc_is_number(const char *s) {
    return nc_is_number_n(s, strlen(s));
}

/* 富扫描结果：除结论外还带回各类字节计数与唯一标签，供报表/落库使用。 */
typedef struct {
    int ok;
    uint8_t label;
    size_t digits;
    size_t dots;
    size_t signs;
    size_t letters;
    size_t spaces;
    size_t bad;
} nc_info_t;

static nc_info_t nc_scan_full(const char *s, size_t n) {
    nc_info_t in;
    memset(&in, 0, sizeof(in));

    if (n == 0) {
        in.label = (uint8_t)NC_REASON_EMPTY;
        return in;
    }

    int first_sign = (s[0] == '+' || s[0] == '-');
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (nc_is_digit(c)) in.digits++;
        else if (c == '.') in.dots++;
        else if (c == '+' || c == '-') in.signs++;
        else if (nc_is_letter(c)) in.letters++;
        else if (nc_is_space(c)) in.spaces++;
        else in.bad++;
    }

    /* 与 nc_is_number_n 同一套语法约束。 */
    int grammar_ok = 1;
    if (in.digits == 0) grammar_ok = 0;
    if (in.dots > 1) grammar_ok = 0;
    if (in.signs != 0) {
        if (in.signs != 1 || !first_sign) grammar_ok = 0;
    }
    if (in.letters || in.spaces || in.bad) grammar_ok = 0;
    in.ok = grammar_ok;

    if (grammar_ok) {
        if (first_sign) {
            in.label = (uint8_t)(in.dots ? NC_SHAPE_SIGNED_DECIMAL
                                         : NC_SHAPE_SIGNED_INT);
        } else {
            in.label = (uint8_t)(in.dots ? NC_SHAPE_DECIMAL
                                         : NC_SHAPE_INT);
        }
        return in;
    }

    /* 非法原因按固定优先级给唯一标签，保证报表各桶互斥、可对账。 */
    if (in.dots > 1) {
        in.label = (uint8_t)NC_REASON_MULTI_DOT;
    } else if (in.letters > 0) {
        in.label = (uint8_t)NC_REASON_LETTER;
    } else if (in.spaces > 0) {
        in.label = (uint8_t)NC_REASON_WHITESPACE;
    } else if (in.digits == 0 && in.signs > 0) {
        in.label = (uint8_t)NC_REASON_BARE_SIGN;
    } else if (in.signs != 0) {
        in.label = (uint8_t)NC_REASON_SIGN_POSITION;
    } else {
        in.label = (uint8_t)NC_REASON_BAD_CHAR;
    }
    return in;
}

int nc_scan_record(const char *s, size_t n, uint8_t *label_out) {
    nc_info_t in = nc_scan_full(s, n);
    if (label_out != NULL) *label_out = in.label;
    return in.ok;
}

size_t nc_classify_lines_ex(const char *buf, size_t len,
                            uint8_t *verdicts, uint8_t *labels,
                            size_t cap, nc_stats_t *stats) {
    if (buf == NULL || cap == 0) return 0;
    if (stats != NULL) {
        nc_stats_init(stats);
        stats->total_bytes = len;
    }

    /*
     * 融合单遍内核：一次走过整块缓冲，边找 '\n' 边跑语法状态机，
     * 每个字节只读一次（传统“先扫行界再逐行判定”要读两遍）。
     * 热形态（90%+ 是 60 位数字行）每个字节在第一个区间比较即命中，
     * 分支全部高度可预测；CR 只可能是行尾终止符，扫描时记为中性，
     * 行末再从有效长度里剥掉。
     */
    size_t rec = 0;
    size_t i = 0;
    while (i < len && rec < cap) {
        size_t start = i;
        int first_sign = (i < len && (buf[i] == '+' || buf[i] == '-'));
        size_t dots = 0, signs = 0, digits = 0;
        int has_letter = 0, has_space = 0, has_bad = 0;

        while (i < len && buf[i] != '\n') {
            unsigned char c = (unsigned char)buf[i];
            if (nc_is_digit(c)) {
                digits++;
            } else if (c == '.') {
                dots++;
            } else if (c == '+' || c == '-') {
                signs++;
            } else if (c == '\r') {
                /* CRLF 的行尾 CR：扫描后从有效长度剥除，不算记录内容 */
            } else if (nc_is_letter(c)) {
                has_letter = 1;
            } else if (nc_is_space(c)) {
                has_space = 1;
            } else {
                has_bad = 1;
            }
            i++;
        }

        /* 行区间 [start, i)；i 停在 '\n' 或 len。剥行尾单个 CR。 */
        size_t line_len = i - start;
        if (line_len > 0 && buf[i - 1] == '\r') {
            line_len--;
        }

        int ok = (line_len > 0) && (digits > 0) && (dots <= 1) &&
                 (!has_letter) && (!has_space) && (!has_bad) &&
                 (signs == 0 || (signs == 1 && first_sign));

        uint8_t label;
        if (ok) {
            if (first_sign)
                label = (uint8_t)(dots ? NC_SHAPE_SIGNED_DECIMAL
                                       : NC_SHAPE_SIGNED_INT);
            else
                label = (uint8_t)(dots ? NC_SHAPE_DECIMAL : NC_SHAPE_INT);
        } else if (line_len == 0) {
            label = (uint8_t)NC_REASON_EMPTY;
        } else if (dots > 1) {
            label = (uint8_t)NC_REASON_MULTI_DOT;
        } else if (has_letter) {
            label = (uint8_t)NC_REASON_LETTER;
        } else if (has_space) {
            label = (uint8_t)NC_REASON_WHITESPACE;
        } else if (digits == 0 && signs > 0) {
            label = (uint8_t)NC_REASON_BARE_SIGN;
        } else if (signs != 0) {
            label = (uint8_t)NC_REASON_SIGN_POSITION;
        } else {
            label = (uint8_t)NC_REASON_BAD_CHAR;
        }

        if (verdicts != NULL) verdicts[rec] = (uint8_t)ok;
        if (labels != NULL) labels[rec] = label;

        if (stats != NULL) {
            stats->records++;
            if (ok) {
                stats->valid++;
                stats->shape[label]++;
            } else {
                stats->invalid++;
                stats->reason[label - NC_REASON_EMPTY]++;
                if (label == NC_REASON_EMPTY) stats->empty++;
                if (label == NC_REASON_LETTER) stats->letter_records++;
            }
            if (signs > 0) stats->signed_cnt++;
            if (dots > 0) stats->dot_cnt++;
            if (line_len > stats->max_len) stats->max_len = line_len;
        }
        rec++;

        if (i < len && buf[i] == '\n') i++; /* 越过换行符 */
    }
    return rec;
}

size_t nc_classify_lines_scalar(const char *buf, size_t len,
                                uint8_t *verdicts, size_t cap,
                                nc_stats_t *stats) {
    /*
     * 判定专用快批（标量回退路径）：融合单遍状态机，每字节只读一次、
     * 状态最少（digits 标志 / dots 计数 / bad 标志），不做标签与分桶。
     * 需要形态/原因标签与报表分桶时走 nc_classify_lines_ex。
     */
    if (buf == NULL || cap == 0) return 0;
    if (stats != NULL) {
        nc_stats_init(stats);
        stats->total_bytes = len;
    }

    size_t rec = 0, i = 0;
    size_t valid = 0, empty = 0, max_len = 0;
    while (i < len && rec < cap) {
        size_t start = i;

        /* 可选的唯一首字符符号：与 nc_is_number_n 同口径，先吃掉 */
        if (i < len && (buf[i] == '+' || buf[i] == '-')) i++;

        int dots = 0, digits = 0, bad = 0;
        while (i < len && buf[i] != '\n') {
            unsigned char c = (unsigned char)buf[i];
            if (nc_is_digit(c)) {
                digits = 1;
            } else if (c == '.') {
                dots++; /* 不提前返回：必须继续扫到行尾以保持分行同步 */
            } else if (c == '\r') {
                /* CRLF 行尾，下面剥除 */
            } else {
                bad = 1;
            }
            i++;
        }

        size_t line_len = i - start;
        if (line_len > 0 && buf[i - 1] == '\r') line_len--;

        int ok = (line_len > 0) && digits && (dots <= 1) && !bad;
        if (verdicts != NULL) verdicts[rec] = (uint8_t)ok;

        if (stats != NULL) {
            if (ok) valid++;
            else if (line_len == 0) empty++;
            if (line_len > max_len) max_len = line_len;
        }
        rec++;

        if (i < len && buf[i] == '\n') i++;
    }

    if (stats != NULL) {
        stats->records = rec;
        stats->valid = valid;
        stats->invalid = rec - valid;
        stats->empty = empty;
        stats->max_len = max_len;
    }
    return rec;
}

/* 公共批量入口：AVX2 快批优先，否则标量融合内核。 */
size_t nc_classify_lines(const char *buf, size_t len,
                         uint8_t *verdicts, size_t cap, nc_stats_t *stats) {
    return nc_cpu_has_avx2()
               ? nc_classify_lines_avx2(buf, len, verdicts, cap, stats)
               : nc_classify_lines_scalar(buf, len, verdicts, cap, stats);
}
