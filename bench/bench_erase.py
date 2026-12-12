# -*- coding: utf-8 -*-
"""erase 验收：五项全过才算完成。

  1. 删完之后长度等于原长减删除长度
  2. 删掉的那段之后的内容前移
  3. 删除长度为零时输出等于输入
  4. 删到末尾时后半段为空
  5. 24M 不超过 61ms；48M 不超过 122ms；单字符也对
"""
import os
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3

LIMITS = {24_000_000: 61.0, 48_000_000: 122.0}


def timed_erase(s, at, k):
    t0 = time.perf_counter()
    out = perf3.erase(s, at, k)
    return out, (time.perf_counter() - t0) * 1e3


def main():
    ok = True

    s = "hello world"
    out = perf3.erase(s, 5, 3)
    good = out == "hellorld" and len(out) == len(s) - 3
    ok &= good
    print("1+2. 长度与前移   [%s] %s" % (out, "OK" if good else "FAIL"))

    out = perf3.erase(s, 5, 0)
    good = out == s
    ok &= good
    print("3. 删零长度       %s" % ("OK" if good else "FAIL: %r" % out))

    out = perf3.erase(s, 8, 100)
    good = out == "hello wo"
    ok &= good
    print("4. 删到末尾       [%s] %s" % (out, "OK" if good else "FAIL"))

    out = perf3.erase("x", 0, 1)
    good = out == ""
    ok &= good
    print("5b. 单字符        %s" % ("OK" if good else "FAIL: %r" % out))

    for n, limit in sorted(LIMITS.items()):
        s = ("abcdefghij" * (n // 10 + 1))[:n]
        at, k = n // 3, n // 4
        out, ms = timed_erase(s, at, k)
        good = (len(out) == n - k and out == s[:at] + s[at + k:] and ms <= limit)
        ok &= good
        print("5a. %d 字符: %7.2f ms (上限 %.0f)  长度与内容%s  %s"
              % (n, ms, limit, "正确" if len(out) == n - k else "错误",
                 "OK" if good else "FAIL"))

    print("PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
