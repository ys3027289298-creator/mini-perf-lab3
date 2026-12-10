# -*- coding: utf-8 -*-
"""p3_glob_match 正确性测试：线性实现 vs 递归回溯基准，结果必须完全一致。"""
import itertools
import os
import random
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3

CHECKS = 0


def check(s, pat, want=None):
    global CHECKS
    fast = perf3.glob_match(s, pat)
    rec = perf3.glob_match_rec(s, pat)
    CHECKS += 1
    if fast != rec:
        raise AssertionError("mismatch s=%r pat=%r fast=%r rec=%r" % (s, pat, fast, rec))
    if want is not None and fast != want:
        raise AssertionError("s=%r pat=%r got=%r want=%r" % (s, pat, fast, want))


def test_empty_pattern():
    # 空模式只匹配空串
    check("", "", True)
    for s in ("a", "ab", "*", "abcdef"):
        check(s, "", False)


def test_fixed_cases():
    cases = [
        ("", "*", True), ("abc", "*", True), ("abc", "abc", True),
        ("abd", "abc", False), ("abc", "a?c", True), ("axc", "a?c", True),
        ("ac", "a?c", False), ("abc", "a*", True), ("abc", "*c", True),
        ("abc", "*b*", True), ("axbxc", "a*b*c", True), ("abc", "a*b*c", True),
        ("axxx", "a*b*c", False), ("abc", "**a**b**c**", True),
        ("", "***", True), ("a", "***a***", True), ("ba", "***a***", True),
        ("ab", "***a***", True), ("xb", "***a***", False),
        ("ab", "***a", False), ("ba", "***a", True),
        ("ab", "a***", True), ("ax", "a***", True), ("xb", "a***", False),
        ("hello world", "h*o*d", True),
        ("hello world", "h*x*d", False), ("abcdef", "a?c*f", True),
        ("abcdef", "a?c*x", False), ("aaa", "a*a", True),
        ("aa", "a*a", True), ("a", "a*a", False),
    ]
    for s, p, w in cases:
        check(s, p, w)


def test_exhaustive():
    # {0,1} 串（长度 0..6）× {0,1,*,?} 模式（长度 1..6），与递归基准逐对对照
    for n in range(7):
        strings = ["".join(t) for t in itertools.product("01", repeat=n)]
        patterns = []
        for plen in range(1, 7):
            patterns.extend("".join(t) for t in itertools.product("01*?", repeat=plen))
        for s in strings:
            for p in patterns:
                check(s, p)


def test_fuzz():
    rng = random.Random(20261210)
    alpha = "ab*?"
    for _ in range(4000):
        s = "".join(rng.choice("ab") for _ in range(rng.randrange(0, 40)))
        p = "".join(rng.choice(alpha) for _ in range(rng.randrange(0, 16)))
        check(s, p)


def test_large():
    # 串长 0..10000 逐档放大（采样档位），5 星号模式与递归基准一致
    s10k = "a" * 10000
    patterns = ["*a*a*a*a*a*", "*a*b*a*b*a", "a*a*a*a*a*", "a?c*f", "*" * 5]
    lens = [0, 1, 2, 3, 7, 16, 31, 32, 63, 64, 100, 255, 1000, 4096, 9999, 10000]
    for n in lens:
        s = s10k[:n]
        for p in patterns:
            check(s, p)
    # 难例：长字面段尾部失配
    s = "a" * 9992 + "z" * 8
    check(s, "*" + "a" * 30 + "X", False)


def test_single_marshal():
    # 整次匹配只过两次封送：一次 FFI 调用（入参进、结果出）
    calls = [0]
    raw = perf3.glob_match

    def counting(s, p):
        calls[0] += 1
        return raw(s, p)

    perf3.glob_match = counting
    try:
        assert perf3.glob_match("a" * 64, "*a*a*a*a*a*") is True
    finally:
        perf3.glob_match = raw
    assert calls[0] == 1, "expected 1 FFI call, got %d" % calls[0]


def main():
    test_empty_pattern()
    test_fixed_cases()
    test_exhaustive()
    test_fuzz()
    test_large()
    test_single_marshal()
    print("ok: %d checks, fast == recursive on every case" % CHECKS)


if __name__ == "__main__":
    main()
