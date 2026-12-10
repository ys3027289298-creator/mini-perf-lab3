#ifndef NUMCHECK_H
#define NUMCHECK_H

#include <stddef.h>
#include <stdint.h>

/*
 * numcheck —— 上报串数字判定快核（perf lab 4）
 *
 * 判定口径与仓库原有 p3_is_number 完全一致（差分测试逐字节核对）：
 *
 *   数字串 = 可选的一个正负号（仅允许在首字节）
 *          + 若干个 ASCII 数字
 *          + 至多一个小数点（位置不限，允许 "1." 与 ".5"）
 *          + 至少一个数字
 *
 * 因此："" / "+" / "-" / "." / "1.2.3" / "1a" / "abc" / "1e3" /
 *       "0x10" / " 12" / 含非 ASCII 字节 一律判假；
 *       "+123" / "-456" / "3.14" / "-0.5" / "+.5" / "1." 判真。
 *
 * 所有判定函数都是纯函数、不做任何堆分配；长度显式版本不预扫 strlen，
 * 正好匹配上报文件按行切出的切片。
 */

/* 逐记录形态标签（合法记录的 shape，同时也是报表分类） */
enum {
    NC_SHAPE_EMPTY           = 0,  /* 空串（仅出现在标签里，verdict=0） */
    NC_SHAPE_INT             = 1,  /* 纯整数 12345 */
    NC_SHAPE_SIGNED_INT      = 2,  /* 带符号整数 +123 / -123 */
    NC_SHAPE_DECIMAL         = 3,  /* 无符号小数 3.14 / 1. / .5 */
    NC_SHAPE_SIGNED_DECIMAL  = 4,  /* 带符号小数 +3.14 / -.5 */

    /* 非法原因标签（>= 10，verdict=0） */
    NC_REASON_EMPTY          = 10, /* 空串 */
    NC_REASON_LETTER         = 11, /* 含 ASCII 字母（a-z / A-Z），如 1e3、abc */
    NC_REASON_MULTI_DOT      = 12, /* 小数点超过一个，如 1.2.3 */
    NC_REASON_BARE_SIGN      = 13, /* 只有符号没有数字，如 + / - */
    NC_REASON_SIGN_POSITION  = 14, /* 符号不在首位或出现多个，如 1-2、--1 */
    NC_REASON_WHITESPACE     = 15, /* 含空白字符（空格/制表/换行等） */
    NC_REASON_BAD_CHAR       = 16  /* 其他非法字节（含非 ASCII、标点等） */
};

typedef struct {
    size_t records;        /* 实际处理的记录条数 */
    size_t valid;          /* 判真条数 */
    size_t invalid;        /* 判假条数 */
    size_t empty;          /* 空串条数 */
    size_t signed_cnt;     /* 首字节为 + / - 的条数（含非法裸符号） */
    size_t dot_cnt;        /* 含小数点的条数（按记录计，多小数点只计一条） */
    size_t shape[5];       /* 按 NC_SHAPE_* 计数（下标 0..4） */
    size_t reason[7];      /* 按 NC_REASON_* - 10 计数 */
    size_t letter_records; /* 含字母的记录数（与 reason[NC_REASON_LETTER-10] 相同） */
    size_t max_len;         /* 最长记录字节数 */
    size_t total_bytes;    /* 参与切分的缓冲字节数 */
} nc_stats_t;

/* 核心判定：显式长度，单遍扫描，零分配。返回 1=数字串，0=否。 */
int nc_is_number_n(const char *s, size_t n);

/* NUL 结尾便捷版（内部一次扫描到 '\0'，不另做 strlen）。 */
int nc_is_number(const char *s);

/* 富扫描：一次扫描同时给出结论、形态/原因标签与分类计数。
 * 供批量管道使用；与 nc_is_number_n 的结论保证一致。 */
int nc_scan_record(const char *s, size_t n, uint8_t *label_out);

/*
 * 把整块上报文本按行切分并逐条判定（'\n' 分行，行尾单个 '\r' 视为 CRLF
 * 去掉；结尾换行只作终止符，不产生幽灵空行；空行本身是一条空串记录）。
 *
 * verdicts：调用方提供、容量 >= cap 的 uint8 数组，逐条写 0/1（可 NULL）。
 * labels  ：可 NULL；非 NULL 时逐条写 NC_SHAPE_* / NC_REASON_*。
 * stats   ：可 NULL；非 NULL 时累计全量统计（不受 cap 截断影响？——
 *           受 cap 限制：只处理前 cap 条，stats 反映已处理部分）。
 * 返回实际处理的记录数（<= cap）。整个函数不调用 malloc。
 */
size_t nc_classify_lines_ex(const char *buf, size_t len,
                            uint8_t *verdicts, uint8_t *labels,
                            size_t cap, nc_stats_t *stats);

size_t nc_classify_lines(const char *buf, size_t len,
                         uint8_t *verdicts, size_t cap, nc_stats_t *stats);

/* 把 nc_stats_t 清零（方便栈上复用）。 */
void nc_stats_init(nc_stats_t *st);

#endif /* NUMCHECK_H */
