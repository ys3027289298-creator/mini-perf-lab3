# -*- coding: utf-8 -*-
"""空白压缩服务端编解码层（服务端编解码路径上的那一段）。

职责很薄：把一条 Python 字符串编码成 UTF-8 字节（任务书里“每条串只带
一次封送”的那一次入向封送），调用 python/perf3.py 的 ctypes 批量入口
``compress_ws_bytes``（整串一次 C 内核调用，单趟完成），计时只包住压缩
调用本身（数据库写入、对象存储、JSON 序列化不计入“压一次多长”）。

返回 dict 里同时带压缩字节、长度、耗时、内核调用次数与对象 key/指纹，
由 API 编排层负责落 SQLite（压缩表）与对象存储。
"""
from __future__ import annotations

import hashlib
import os
import sys
import time
import uuid

_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
_PYDIR = os.path.join(_ROOT, "python")
if _PYDIR not in sys.path:
    sys.path.insert(0, _PYDIR)

import perf3  # noqa: E402


def new_object_key() -> str:
    """对象存储 key：ws/YYYYMMDD/<16hex>.bin（S3 风格的前缀+唯一名）。"""
    return "ws/%s/%s.bin" % (time.strftime("%Y%m%d"), uuid.uuid4().hex[:16])


def compress_text(text: str) -> dict:
    """压缩一条文本，返回结果字典（不碰数据库/对象存储）。

    - 输入必须是 str；UTF-8 编码一次；
    - C 内核走长度显式的单趟查表实现，结果与 ws_baseline 逐字符参考一致；
    - ``marshal_calls`` 用 C 内核账本在调用前后的差值核对（正常为 1）。
    """
    if not isinstance(text, str):
        raise TypeError("compress_text 只接受 str")
    data = text.encode("utf-8")  # 唯一一次 str -> bytes 封送

    calls_before = perf3.ws_stats()["calls"]
    t0 = time.perf_counter()
    compressed = perf3.compress_ws_bytes(data)  # bytes 入参，不再编码
    elapsed_us = (time.perf_counter() - t0) * 1e6
    calls_after = perf3.ws_stats()["calls"]

    if not isinstance(compressed, bytes):
        raise RuntimeError("ctypes 入口未返回 bytes")
    return {
        "input_len": len(data),
        "output_len": len(compressed),
        "compressed": compressed,
        "elapsed_us": elapsed_us,
        "marshal_calls": max(0, calls_after - calls_before),
        "sha256": hashlib.sha256(compressed).hexdigest(),
        "object_key": new_object_key(),
        "kernel": "p3_ws_compress_n",
    }


def run_benchmark(sizes, reps=50, warm=20):
    """对给定长度档跑 min-of-N 基准，返回每档指标（供基准表/前端面板）。"""
    import ws_baseline as wb  # noqa: E402

    rows = []
    for n in sizes:
        block = (
            "  the quick brown fox\tjumps over\n"
            "the lazy dog  \r\n"
            "  hello   world\vfoo\fbar\tbaz  "
        )
        s = (block * (n // len(block) + 1))[:n]
        assert perf3.compress_ws(s) == wb.compress_ws_py(s)

        for _ in range(min(warm, reps)):
            perf3.compress_ws(s)
        best = float("inf")
        for _ in range(reps):
            t0 = time.perf_counter()
            perf3.compress_ws(s)
            dt = (time.perf_counter() - t0) * 1e6
            if dt < best:
                best = dt
        rows.append({"n": n, "best_us": best,
                     "limit_us": max(2.0, 1500.0 * n / 1_000_000.0)})
    return rows
