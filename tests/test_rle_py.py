# -*- coding: utf-8 -*-
"""rle_decode 绑定与正确性测试。"""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3


def make_encoded(out_len, run_len):
    parts = []
    remaining = out_len
    c = 0
    while remaining:
        r = min(run_len, remaining)
        parts.append(str(r).encode() + bytes([65 + (c % 26)]))
        remaining -= r
        c += 1
    return b"".join(parts)


def main():
    fails = []

    def check(cond, name):
        print(("  ok  " if cond else "FAIL  ") + name)
        if not cond:
            fails.append(name)

    # 基础往返
    enc = b"3a3b3c1d"
    check(perf3.rle_decode(enc) == b"aaabbbcccd", "基础解码")
    check(perf3.rle_dst_len(enc) == 10, "dst_len=10")

    # 零计数段
    check(perf3.rle_decode(b"3a0b2c") == b"aaacc", "零计数段跳过")
    check(perf3.rle_dst_len(b"0a0b") == 0, "全零段长度为 0")
    check(perf3.rle_decode(b"0a0b") == b"", "全零段解出空 bytes")

    # 多位数 run / memset 路径
    big = perf3.rle_decode(b"10000q")
    check(len(big) == 10000 and big == b"q" * 10000, "10000 长 run 逐字节正确")

    # 二进制安全（NUL 与 0xFF 作字面字节；注意计数仍是 ASCII 数字）
    bin_in = b"3" + b"\x00" + b"2" + b"\xff" + b"1Z"
    bin_out = perf3.rle_decode(bin_in)
    check(bin_out == b"\x00\x00\x00" + b"\xff\xff" + b"Z", "NUL/0xFF 二进制安全")

    # 逐字节一致性：多种分布与纯 Python 参考实现对照
    for out_len in (1, 7, 255, 2400, 4096):
        for run_len in (1, 2, 3, 7, 50, 200):
            e = make_encoded(out_len, run_len)
            got = perf3.rle_decode(e)
            ref = perf3.rle_decode_py(e)
            check(got == ref and len(got) == out_len,
                  "一致性 out=%d run=%d" % (out_len, run_len))

    # 随机字节数据：用 C 编码器编码真实样本后解码对照。
    # 该文本 RLE 格式的字面量不能是 ASCII 数字（会与计数字段冲突），
    # 因此在 0..255 中排除 0x30..0x39；NUL 与高字节仍参与，覆盖二进制路径。
    import random
    alphabet = [b for b in range(256) if not (0x30 <= b <= 0x39)]
    rng = random.Random(42)
    for _ in range(20):
        sample = bytes(alphabet[rng.randrange(len(alphabet))]
                       for _ in range(rng.randrange(1, 500)))
        # 自己按 RLE 格式编码（允许 NUL 字面量）
        parts = []
        i = 0
        while i < len(sample):
            j = i
            while j < len(sample) and sample[j] == sample[i]:
                j += 1
            parts.append(str(j - i).encode() + sample[i:i + 1])
            i = j
        e = b"".join(parts)
        check(perf3.rle_decode(e) == sample, "随机二进制样本往返")

    # 非法输入
    for bad in (b"a3b", b"12", b"x", b"99999999999999999999999999a"):
        try:
            perf3.rle_decode(bad)
            check(False, "非法输入应报错: %r" % bad)
        except ValueError:
            check(True, "非法输入报错: %r" % bad)

    # 预分配缓冲接口
    got, buf = perf3.rle_decode_into(b"5h", 16)
    check(got == b"hhhhh", "rle_decode_into 正常")
    # 缓冲复用：同一缓冲连续解两批
    got2, _ = perf3.rle_decode_into(b"3z", 16, out=buf)
    check(got2 == b"zzz", "rle_decode_into 缓冲复用")
    try:
        perf3.rle_decode_into(b"10h", 5)
        check(False, "缓冲不足应报错")
    except ValueError:
        check(True, "缓冲不足报错")

    # 空输入
    check(perf3.rle_decode(b"") == b"", "空输入")
    check(perf3.rle_dst_len(b"") == 0, "空输入长度 0")

    print()
    if fails:
        print("失败 %d 项: %s" % (len(fails), fails))
        sys.exit(1)
    print("全部通过")


if __name__ == "__main__":
    main()
