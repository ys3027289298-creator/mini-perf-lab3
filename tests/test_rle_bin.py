# -*- coding: utf-8 -*-
"""二进制 RLE 的 Python 侧单元测试：字节安全、往返、批量、损坏输入。"""
import os
import random
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3


def check(cond, msg):
    if not cond:
        raise AssertionError(msg)


def roundtrip(data, tag):
    enc = perf3.rle_bin(data)
    check(perf3.rle_bin_decode(enc, len(data)) == data, f"roundtrip: {tag}")
    check(perf3.rle_bin_decode(enc) == data, f"roundtrip without orig_len: {tag}")
    bound = perf3._LIB.p3_rle_bin_maxlen(len(data))
    check(len(enc) <= bound, f"within maxlen bound: {tag}")


def main():
    roundtrip(b"", "empty")
    roundtrip(b"x", "one byte")
    roundtrip(b"aaabbbcccd", "basic")
    roundtrip(bytes(range(256)), "full byte domain incl NUL")
    roundtrip(b"\x00" * 1000, "all NUL")
    roundtrip(b"Q" * 4096, "long run crossing 128-blocks")
    roundtrip(bytes(i & 0xFF for i in range(5000)), "incompressible")

    # 全不同字节必须变长，且膨胀不超过 1.5x（n>=2）
    distinct = bytes(range(256)) * 16
    enc = perf3.rle_bin(distinct)
    check(len(enc) > len(distinct), "incompressible expands")
    check(len(enc) <= 1.5 * len(distinct), "expansion <= 1.5x")

    # 批量：一次封送、逐条长度可查、整批往返
    items = [b"aaaa", b"abcdef", b"z" * 130, b"\x00\x00\x01\x01", b""]
    compressed = perf3.rle_bin_batch(items)
    check(len(compressed) == len(items), "batch size")
    check(all(isinstance(c, bytes) for c in compressed), "batch item type")
    sizes = [len(x) for x in items]
    check(perf3.rle_bin_decode_batch(compressed, sizes) == items, "batch roundtrip")
    check(perf3.rle_bin_decode_batch(compressed) == items,
          "batch roundtrip with server-side length probe")

    # 空批次
    check(perf3.rle_bin_batch([]) == [], "empty batch encode")
    check(perf3.rle_bin_decode_batch([]) == [], "empty batch decode")

    # 零拷贝视图接口：只接受可写 bytearray，结果与拷贝路径一致
    ba = bytearray(b"aaabbbcccd") * 100
    check(perf3.rle_bin_view(ba) == perf3.rle_bin(bytes(ba)), "view matches copy path")
    check(perf3.rle_bin_decode(perf3.rle_bin_view(ba), len(ba)) == bytes(ba),
          "view roundtrip")
    try:
        perf3.rle_bin_view(b"immutable")
    except TypeError:
        pass
    else:
        raise AssertionError("immutable buffer must be rejected")
    check(perf3.rle_bin_view(bytearray()) == b"", "view empty")

    # 损坏输入要抛错，不能静默产出错误数据
    for bad in (bytes([128, 97]), bytes([5, 97, 98]), bytes([255])):
        try:
            perf3.rle_bin_decode(bad)
        except RuntimeError:
            pass
        else:
            raise AssertionError("malformed input must raise")

    # 随机模糊：随机游程 + 纯随机不可压缩数据
    rng = random.Random(98765)
    for _ in range(500):
        n = rng.randrange(0, 3000)
        parts = []
        while sum(len(x) for x in parts) < n:
            run = rng.randrange(1, 200)
            parts.append(bytes([rng.randrange(256)]) * run)
        data = b"".join(parts)[:n]
        roundtrip(data, "fuzz runs")
        rnd = bytes(rng.randrange(256) for _ in range(n))
        roundtrip(rnd, "fuzz random")
        # 上界始终充分；1.5n 约束对所有 n>=2 成立
        check(len(perf3.rle_bin(rnd)) <= perf3._maxlen(n), "fuzz within maxlen bound")
        if n >= 2:
            check(len(perf3.rle_bin(rnd)) <= 1.5 * n, "fuzz 1.5x bound")

    # 旧文本 RLE 仍可用（基线对照保留）
    check(perf3.rle("aaabbbcccd") == "3a3b3c1d", "legacy text rle unchanged")

    print("test_rle_bin.py: all checks passed")


if __name__ == "__main__":
    main()
