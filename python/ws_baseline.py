# -*- coding: utf-8 -*-
"""空白压缩的纯 Python 逐字符参考实现（慢基线 / 正确性 oracle）。

任务书要求快路径“结果与逐字符处理完全一致”，本模块就是那份逐字符处理：
每个字符都过一次 Python 循环分支，不调用任何 C 扩展、不使用正则。

语义（与 src/perf3.c 的 p3_ws_compress_impl 逐行同构）：
  * 空白 = str.isspace() 判定；对 ASCII 语料即 `` \\t \\n \\v \\f \\r `` 与空格，
    与 C 查表集合一致；
  * 扫到空白 run 只置 ``run_open``，不立刻产出；
  * 遇到 run 之后第一个非空白字符时，若已有输出才补一个空格 ——
    所以前导空白被丢弃、尾部空白不会留下分隔空格，首尾空白一起去掉；
  * 内部任意长度的连续空白折叠成恰好一个 ASCII 空格；
  * 全空白 -> ""；没有空白 -> 原串原样返回。
"""

from __future__ import annotations


def compress_ws_py(s: str) -> str:
    """最直白的逐字符实现：一次迭代一个字符。"""
    if not isinstance(s, str):
        raise TypeError("compress_ws_py 只接受 str")
    out: list[str] = []
    run_open = False
    for ch in s:
        if ch.isspace():
            run_open = True
        else:
            if run_open and out:
                out.append(" ")
            run_open = False
            out.append(ch)
    return "".join(out)


def compress_ws_py_indexed(s: str) -> str:
    """第二份独立写法：按下标逐字符处理，用于交叉验证参考实现自身。"""
    if not isinstance(s, str):
        raise TypeError("compress_ws_py_indexed 只接受 str")
    n = len(s)
    lo = 0
    while lo < n and s[lo].isspace():
        lo += 1
    hi = n
    while hi > lo and s[hi - 1].isspace():
        hi -= 1
    if lo >= hi:
        return ""
    out: list[str] = []
    prev_ws = False
    for i in range(lo, hi):
        ch = s[i]
        ws = ch.isspace()
        if ws:
            if not prev_ws:
                out.append(" ")
        else:
            out.append(ch)
        prev_ws = ws
    return "".join(out)


def compress_ws_strip_collapse(s: str) -> str:
    """第三份参照：经典 ``' '.join(s.split())`` 语义（split 按任意空白切分）。

    注意：``str.split()`` 还会识别 Unicode 空白；在本任务的 ASCII 语料上
    三份实现与 C 快路径必须完全相同。
    """
    return " ".join(s.split())
