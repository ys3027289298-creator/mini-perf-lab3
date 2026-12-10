# -*- coding: utf-8 -*-
"""上报串语料生成与独立 Python 参考判定（纯标准库、固定种子、可重复）。

默认语料 10000 条，与题面“判一万条”的故事同规模；其中约七成八为合法
数字串（60 字符为主，覆盖带正负号 / 恰好一个小数点），其余为空串、
带字母、多小数点、裸符号、空白与其他非法字符。各分类条数固定，写入
manifest 供验收与管道对账。
"""
import json
import os

SCHEMA = "num-report/v1"
DEFAULT_SEED = 20261211

# 分类 -> (条数, 期望判定)。顺序即生成顺序，条数合计 = DEFAULT_N。
CATEGORY_PLAN = [
    ("int60",            3200, True),   # 60 位纯数字
    ("signed_int60",     1600, True),   # 符号 + 59 位数字
    ("decimal60",        1600, True),  # 30 位数字 + '.' + 29 位 = 60
    ("signed_decimal60",  1200, True),  # 符号 + 29 数字 + '.' + 29 数字 = 60
    ("short_valid",       200, True),   # 短边界用例
    ("empty",             250, False),   # 空串（空行）
    ("letter",           1100, False),  # 含字母（1e3 / abc / 59 数字+a）
    ("multi_dot",         400, False),  # 两个小数点
    ("bare_sign",         150, False),  # 只有 + / -
    ("whitespace",        200, False),  # 含空白
    ("other",             100, False),   # # / _ / 多符号 / 高字节等
]
DEFAULT_N = sum(c[1] for c in CATEGORY_PLAN)  # 10000

_SHORT_VALID = ["3.14", "+1", "-0", "0.0", ".5", "1.", "123",
                "+.5", "-1.", "0", "+0", "-0.0", "9" * 58 + ".1"]
_LETTER_TEMPLATES = ["abc123", "1e3", "12a", "a12", "NaN", "Infinity",
                     "0x1F", "123abc", "A", "x" * 10]


class LCG:
    """与 C 基准相同常数的确定性 LCG（仅用于造数，不参与判定）。"""

    def __init__(self, seed=DEFAULT_SEED):
        self.s = seed & 0xFFFFFFFF

    def u32(self):
        self.s = (self.s * 1103515245 + 12345) & 0xFFFFFFFF
        return self.s

    def digit(self):
        return str(self.u32() % 10)

    def digits(self, n):
        return "".join(self.digit() for _ in range(n))

    def choice(self, seq):
        return seq[self.u32() % len(seq)]


def oracle_is_number(s):
    """独立 Python 参考判定，口径与 C p3_is_number / nc_is_number_n 相同：
    可选首字符 +/-；其后只允许数字与至多一个 '.'；至少一个数字。"""
    if not isinstance(s, str) or len(s) == 0:
        return False
    i = 0
    if s[0] in "+-":
        i = 1
        if len(s) == 1:
            return False
    dot = 0
    dig = False
    while i < len(s):
        c = s[i]
        if "0" <= c <= "9":
            dig = True
        elif c == ".":
            dot += 1
            if dot > 1:
                return False
        else:
            return False
        i += 1
    return dig


def slow_is_number_loop(s):
    """“现在的慢判定”：纯 Python 逐字符循环（60 字符实测 ~0.9-1.1us）。"""
    return oracle_is_number(s)


def slow_is_number_regex(s, _re=None):
    """另一种常见旧实现：预编译正则 fullmatch（同量级 ~1us）。"""
    import re
    if _re is None:
        _re = re.compile(r"^[+-]?\d*\.?\d+$")
    return bool(_re.match(s))


def _gen_one(cat, idx, rng):
    if cat == "int60":
        return rng.digits(60)
    if cat == "signed_int60":
        return ("-" if idx % 2 else "+") + rng.digits(59)
    if cat == "decimal60":
        return rng.digits(30) + "." + rng.digits(29)
    if cat == "signed_decimal60":
        return ("-" if idx % 2 else "+") + rng.digits(29) + "." + rng.digits(29)
    if cat == "short_valid":
        return _SHORT_VALID[idx % len(_SHORT_VALID)]
    if cat == "empty":
        return ""
    if cat == "letter":
        if idx % 3 == 0:
            return rng.digits(59) + rng.choice("abcdefghijklmnopqrstuvwxyzABCDEF")
        return rng.choice(_LETTER_TEMPLATES) + rng.digits(
            max(0, 60 - len(rng.choice(_LETTER_TEMPLATES))))
    if cat == "multi_dot":
        body = rng.digits(58)
        return body[:20] + "." + body[20:40] + "." + body[40:]
    if cat == "bare_sign":
        return "-" if idx % 2 else "+"
    if cat == "whitespace":
        kind = idx % 3
        if kind == 0:
            return "   " + rng.digits(57)
        if kind == 1:
            return rng.digits(57) + "   "
        return rng.digits(28) + "\t" + rng.digits(30)
    if cat == "other":
        return ["#" + rng.digits(59),
                rng.digits(30) + "_" + rng.digits(28),
                "--" + rng.digits(58),
                rng.digits(29) + "-" + rng.digits(30),
                "\x80" + rng.digits(59),
                rng.digits(20) + "?" + rng.digits(39)][idx % 6]
    raise ValueError(cat)


def generate_records(n=DEFAULT_N, seed=DEFAULT_SEED):
    """按 CATEGORY_PLAN 的固定比例生成 n 条；n == DEFAULT_N 时条数精确。"""
    rng = LCG(seed)
    if n == DEFAULT_N:
        records = []
        for cat, count, _expect in CATEGORY_PLAN:
            for i in range(count):
                records.append(_gen_one(cat, i, rng))
        return records
    # 任意规模：按计划权重循环取类，保证形态混合稳定
    cats = [(cat, exp) for cat, _c, exp in CATEGORY_PLAN]
    records = []
    counters = {}
    for k in range(n):
        cat, _exp = cats[k % len(cats)]
        i = counters.get(cat, 0)
        counters[cat] = i + 1
        records.append(_gen_one(cat, i, rng))
    return records


def generate_60_corpus(n, seed=777):
    """生成 n 条严格 60 字符的行（与 tests/bench_numcheck.c 的突变模式
    同思路：随机数字底 + 少量符号/小数点/字母/双点突变），供 1M 基准。"""
    rng = LCG(seed)
    out = []
    for k in range(n):
        row = [rng.digit() for _ in range(60)]
        if k % 5 == 0:
            row[0] = "-"
        if k % 7 == 0:
            row[30] = "."
        if k % 13 == 0:
            row[59] = "a"
        if k % 17 == 0:
            row[20] = "."
        out.append("".join(row))
    return out


def records_to_text(records):
    """一行一条；空串写成空行；末尾补 '\n' 终止最后一条。"""
    return "\n".join(records) + "\n"


def write_report(path, n=DEFAULT_N, seed=DEFAULT_SEED):
    records = generate_records(n, seed)
    text = records_to_text(records)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write(text)
    manifest = build_manifest(records, seed)
    manifest_path = os.path.splitext(path)[0] + ".manifest.json"
    with open(manifest_path, "w", encoding="utf-8") as f:
        json.dump(manifest, f, ensure_ascii=False, indent=2, sort_keys=True)
        f.write("\n")
    return records, manifest, manifest_path


def build_manifest(records, seed=DEFAULT_SEED):
    expected_valid = sum(1 for r in records if oracle_is_number(r))
    cat_counts = []
    for cat, count, expect in CATEGORY_PLAN:
        if len(records) == DEFAULT_N:
            cat_counts.append({"id": cat, "planned": count,
                              "expect_valid": expect})
    return {
        "schema": SCHEMA,
        "seed": seed,
        "n": len(records),
        "line_ending": "lf",
        "canonical_length": 60,
        "grammar": "[+-]?[0-9]*\\.?[0-9]* with at least one digit; "
                   "at most one dot; sign only at byte 0",
        "categories": cat_counts,
        "expected": {
            "total": len(records),
            "valid": expected_valid,
            "invalid": len(records) - expected_valid,
            "empty": sum(1 for r in records if r == ""),
        },
    }


def load_manifest(path):
    with open(path, encoding="utf-8") as f:
        return json.load(f)
