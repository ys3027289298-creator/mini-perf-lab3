# -*- coding: utf-8 -*-
"""test_tokx_py.py —— python/tokx.py 绑定与“逐字符判定”参考的差分测试。

用 `python3 -I tests/test_tokx_py.py` 运行（隔离模式，仅依赖标准库）。
覆盖题面全部语义线 + 数千组随机对拍（str/bytes 两个域、0..10 个分隔符、
高字节、段内 NUL），以及 UTF-8 中文 + ASCII 分隔符和非 ASCII 分隔符兜底。
"""
import os
import random
import struct
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_PY = os.path.join(_HERE, "..", "python")
sys.path.insert(0, os.path.abspath(_PY))

import tokx  # noqa: E402

CHECKS = 0
FAILS = 0


def check(cond, msg):
    global CHECKS, FAILS
    CHECKS += 1
    if not cond:
        FAILS += 1
        print("  FAIL:", msg)


def eq(a, b, msg):
    check(a == b, "%s: got=%r want=%r" % (msg, a if len(str(a)) < 200 else "<long>",
                                          b if len(str(b)) < 200 else "<long>"))


# ---------------------------------------------------------------- 固定向量
def fixed_cases():
    # (输入, 分隔符, 期望 list[str])；全部走 str + ASCII 分隔符的 C 快路径
    cases = [
        ("a,,b,,,c", ",", ["a", "b", "c"]),
        (",a,b,", ",", ["a", "b"]),
        (",,", ",", []),
        ("", ",", []),
        ("abc", "", ["abc"]),          # 空分隔符集合：整串一个词
        ("", "", [""]),                # 空集合 + 空串：约定一个空词
        ("a,b;c|d", ",;|", ["a", "b", "c", "d"]),
        ("  a  b ", " ", ["a", "b"]),
        ("a\t\tb", "\t", ["a", "b"]),
        ("a\nb\n", "\n", ["a", "b"]),
        ("检索 引擎,token;查询", " ,;", ["检索", "引擎", "token", "查询"]),
        ("w000000,w000001", ",", ["w000000", "w000001"]),
    ]
    for i, (s, d, want) in enumerate(cases):
        got = tokx.tokenize(s, d)
        eq(got, want, "fixed str#%d %r/%r" % (i, s, d))
        # 与纯 Python 逐码点参考一致
        eq(tokx.tokenize_ref(s, d), want, "ref str#%d" % i)

    # bytes 域 + 高字节 / 段内 NUL
    bcases = [
        (b"a,,b", b",", [b"a", b"b"]),
        (b"\xff\xfe,\xff", b",", [b"\xff\xfe", b"\xff"]),
        (b"a\x00b,,c\x00", b",", [b"a\x00b", b"c\x00"]),
        (b"", b",", []),
        (b"", b"", [b""]),
        (b"x", b"", [b"x"]),
    ]
    for i, (data, d, want) in enumerate(bcases):
        eq(tokx.tokenize_bytes(data, d), want, "fixed bytes#%d" % i)
        eq(tokx.tokenize_ref_bytes(data, d), want, "ref bytes#%d" % i)

    # 非 ASCII 分隔符走逐码点兜底
    eq(tokx.tokenize("你好，世界；再见", "，；"), ["你好", "世界", "再见"], "unicode delim")
    eq(tokx.tokenize_ref("你好，世界；再见", "，；"), ["你好", "世界", "再见"], "unicode ref")


# ---------------------------------------------------------------- 随机对拍
def fuzz_bytes(seed, rounds=2500):
    rnd = random.Random(seed)
    pool = list(b",;| \t\n\r:\x7f\xffab09")
    for t in range(rounds):
        nd = rnd.randrange(0, 11)
        dset = list({rnd.choice(pool) for _ in range(nd)})
        db = bytes(dset)
        n = rnd.randrange(0, 500)
        chars = []
        for _ in range(n):
            r = rnd.random()
            if dset and r < 0.35:
                chars.append(rnd.choice(dset))
            elif r < 0.6:
                chars.append(ord("a") + rnd.randrange(26))
            else:
                chars.append(rnd.choice(pool))
        data = bytes(chars)

        want = tokx.tokenize_ref_bytes(data, db)
        got = tokx.tokenize_bytes(data, db)
        eq(got, want, "fuzz-bytes seed=%d t=%d n=%d nd=%d" % (seed, t, n, len(dset)))

        # count_words 与词数一致
        eq(tokx.count_words(data, db), len(want), "count fuzz t=%d" % t)

        # cut_index 的起点必须指向每个词在原串中的首字节
        starts = tokx.cut_index(data, db)
        eq(len(starts), len(want), "index len t=%d" % t)
        if len(starts) == len(want):
            for i, w in enumerate(want):
                check(data[starts[i]:starts[i] + len(w)] == w,
                      "index span t=%d i=%d" % (t, i))


def fuzz_str_ascii(seed, rounds=1500):
    rnd = random.Random(seed + 1000)
    dchars = [",", ";", "|", " ", "\t", "\n", ":"]
    alpha = "abcdefghijklmnopqrstuvwxyz0123456789"
    cjk = "检索引擎分词排序数据库对象存储前端接口"
    for t in range(rounds):
        nd = rnd.randrange(0, 5)
        dset = list({rnd.choice(dchars) for _ in range(nd)})
        ds = "".join(dset)
        n = rnd.randrange(0, 300)
        out = []
        for _ in range(n):
            r = rnd.random()
            if dset and r < 0.3:
                out.append(rnd.choice(dset))
            elif r < 0.75:
                out.append(rnd.choice(alpha))
            else:
                out.append(rnd.choice(cjk))
        s = "".join(out)
        want = tokx.tokenize_ref(s, ds)
        got = tokx.tokenize(s, ds)  # ASCII 分隔符 -> C 字节路径
        eq(got, want, "fuzz-str seed=%d t=%d" % (seed, t))


# ---------------------------------------------------------------- 大负载
def large_correctness():
    N = 20000
    words = ["w%06d" % i for i in range(N)]
    data = (" ".join(words)).encode("utf-8")
    got = tokx.tokenize_bytes(data, b" ")
    eq(len(got), N, "large word count")
    eq(got[0], b"w000000", "large first")
    eq(got[-1], ("w%06d" % (N - 1)).encode(), "large last")
    starts = tokx.cut_index(data, b" ")
    eq(len(starts), N, "large index count")
    eq(starts[1], len(words[0]) + 1, "large second start")
    # BlobResult 偏移自洽
    r = tokx.cut_blob(data, b" ")
    eq(r.w, N, "blob large w")
    eq(r.payload_len, len(data) - (N - 1), "blob large payload_len")
    bw = r.words_bytes()
    eq(bw[-1], words[-1].encode(), "blob large last word")


def blob_layout():
    r = tokx.cut_blob(b"a,,b", b",")
    eq(r.magic if hasattr(r, "magic") else struct.unpack_from("<I", r.blob, 0)[0],
       tokx.TOKX_MAGIC, "blob magic")
    eq((r.n, r.w, r.payload_len), (4, 2, 2), "blob header fields")
    eq(r.offsets, (0, 1, 2), "blob offsets")
    eq(r.words(), ["a", "b"], "blob words str")
    eq(r.word_bytes(0), b"a", "blob word_bytes")
    try:
        r.word(99)
        check(False, "越界应抛 IndexError")
    except IndexError:
        pass


def main():
    fixed_cases()
    fuzz_bytes(20261211, 2500)
    fuzz_bytes(987654321, 1200)   # 换种子再跑一批（含不同随机序列）
    fuzz_str_ascii(424242, 1500)
    large_correctness()
    blob_layout()
    print("test_tokx_py: %d checks, %d failures; native impl=%s"
          % (CHECKS, FAILS, tokx.native_impl().decode()))
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
