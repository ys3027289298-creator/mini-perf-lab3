# -*- coding: utf-8 -*-
"""p3_erase 性质测试：对照参考实现 s[:at] + s[at+k:]。"""
import os
import random
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3


def ref(s, at, k):
    return s[:at] + s[at + k:]


def check(s, at, k):
    got = perf3.erase(s, at, k)
    want = ref(s, at, k)
    assert got == want, "erase(%r, %d, %d) = %r, want %r" % (s, at, k, got, want)
    assert len(got) == len(want), "长度不对: %d != %d" % (len(got), len(want))


def main():
    # 五项验收对应的定点用例
    check("hello world", 5, 3)          # 长度 = 原长 - 删除长度，后段前移
    check("hello world", 5, 0)          # 删除长度为零 -> 输出等于输入
    check("hello world", 8, 100)        # 删到末尾 -> 后半段为空
    check("hello world", 11, 5)         # 起点在末尾 -> 不变
    check("x", 0, 1)                    # 只有一个字符
    check("", 0, 0)                     # 空串
    check("", 0, 5)
    # 随机对拍
    rng = random.Random(20261212)
    for _ in range(2000):
        n = rng.randrange(0, 200)
        s = "".join(rng.choice("abcxyz 123") for _ in range(n))
        at = rng.randrange(0, n + 2)
        k = rng.randrange(0, n + 3)
        check(s, at, k)
    print("test_erase: all OK")


if __name__ == "__main__":
    main()
