# -*- coding: utf-8 -*-
"""
p3_unescape_html 的 Python 侧验收（make test 运行，退出码非 0 即失败）。

逐条对应题面标准：
  1. 五个实体各自还原成原字符：&amp; &lt; &gt; &quot; &#39;
     （另兼容 &apos; / &#x27; 与数字引用）；
  2. 与独立参考实现逐串一致（固定用例 + 小字母表穷举 + 随机 fuzz，
     含中文与 emoji 的 UTF-8）；
  3. 还原结果一直能跟原始对上：五实体转义参考往返 + 标准库 html.unescape；
  4. 没有实体时原样返回（扩展路径返回同一个对象，str 与 bytes 皆是）；
  5. 产品路径（CPython 扩展 _p3unescape）与 ctypes 回退路径逐串对账；
  6. 峰值内存口径：tracemalloc 实测一次产品调用的峰值 Python 堆 /
     输出字节数 <= 1.2（2400 / 720000 / 1000000 三档）；
  7. 长度 API 与实际输出一致。
性能档位在 bench/bench_unescape_accept.py。
"""
import html
import itertools
import os
import random
import sys
import tracemalloc

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3  # noqa: E402

# 题面五个实体 -> 原字符（FIVE 按 (实体, 原字符) 排列）
FIVE = [("&amp;", "&"), ("&lt;", "<"), ("&gt;", ">"), ("&quot;", '"'), ("&#39;", "'")]
FIVE_MAP = dict(FIVE)                       # 实体 -> 原字符（参考解码器用）
CHAR_TO_ENT = {c: e for e, c in FIVE}       # 原字符 -> 实体（参考转义/夹具用）

# 内核额外兼容的等价写法（测试它们也能还原）
ALIASES = {"&apos;": "'", "&#x27;": "'", "&#X27;": "'",
           "&#38;": "&", "&#60;": "<", "&#62;": ">", "&#34;": '"',
           "&#x26;": "&", "&#X26;": "&", "&#x3c;": "<", "&#X3C;": "<",
           "&#x3e;": ">", "&#X3E;": ">", "&#x22;": '"', "&#X22;": '"'}

# 独立参考解码器（最长优先单遍扫描；与 C 内核独立编写）
_REF_TABLE = sorted(list(FIVE) + list(ALIASES.items()), key=lambda kv: -len(kv[0]))


def ref_unescape(s):
    out = []
    i, n = 0, len(s)
    while i < n:
        if s[i] != "&":
            out.append(s[i]); i += 1; continue
        for ent, ch in _REF_TABLE:
            if s.startswith(ent, i):
                out.append(ch); i += len(ent); break
        else:
            out.append("&"); i += 1
    return "".join(out)


def ref_escape_five(s):
    return "".join(CHAR_TO_ENT.get(c, c) for c in s)


_FILLER = ("Frontend report line with ordinary words, numbers 12345, punctuation "
           "like commas and periods; payload text carried from the web client. ")


def make_reported(n):
    """构造长度恰好 n 的五实体上报转义串（与 C alloc/bench 同分布）。"""
    ents = [e for e, _ in FIVE]
    chars = [c for _, c in FIVE]
    k = max(1, n // 200) if n >= 12 else 0
    expansion = sum(len(ents[j % 5]) - 1 for j in range(k))
    raw_len = n - expansion
    raw = (_FILLER * (raw_len // len(_FILLER) + 1))[:raw_len]
    ch = list(raw)
    for j in range(k):
        ch[(100 + j * 173) % raw_len] = chars[j % 5]
    raw = "".join(ch)
    out = ref_escape_five(raw)
    assert len(out) == n, (len(out), n)
    return out


def test_five_entities_and_fixed():
    for ent, ch in FIVE:
        assert perf3.unescape_html(ent) == ch, ent
        assert perf3._unescape_html_ctypes(ent) == ch, ent
        assert perf3.unescape_html_bytes(ent) == ch.encode("ascii"), ent
    assert perf3.unescape_html("&amp;&lt;&gt;&quot;&#39;") == "&<>\"'"
    cases = [
        ("", ""),
        ("abc", "abc"),
        ("no entity here", "no entity here"),
        ("ab&amp;cd&lt;ef&gt;g&quot;h&#39;i", "ab&cd<ef>g\"h'i"),
        ("&lt;script&gt;alert(1)&lt;/script&gt;", "<script>alert(1)</script>"),
        ("he said &quot;hi&quot; &amp; bye", "he said \"hi\" & bye"),
        ("a=1&amp;b=2&#39;x&#39;", "a=1&b=2'x'"),
        ("&apos; it&#x27;s &#X27;ok&#X27;", "' it's 'ok'"),
        ("&#38;&#60;&#62;&#34; and &#x26;&#x3c;&#x3e;&#x22;", "&<>\" and &<>\""),
        ("&notanentity;", "&notanentity;"),     # 未知实体原样
        ("&amp", "&amp"),                        # 缺分号
        ("&#39", "&#39"),
        ("&;", "&;"),
        ("&&amp;", "&&"),
        ("&amp;lt;", "&lt;"),                    # 单遍不递归
        ("标题 &amp; 正文 &lt;b&gt; 和 😀&#39;", "标题 & 正文 <b> 和 😀'"),
    ]
    for s, want in cases:
        got = perf3.unescape_html(s)
        assert got == want, (s, got, want)
        assert got == ref_unescape(s), s
        assert perf3._unescape_html_ctypes(s) == want, s
        assert perf3.unescape_html_bytes(s) == want.encode("utf-8"), s
    print("five entities / aliases / fixed / UTF-8-emoji: PASS")


def test_exhaustive_and_fuzz():
    # 小字母表长度 0..6 全穷举（6^0+...+6^6 = 55987），字母表含
    # &#39; 的全部构成字符与命名实体片段。
    alpha = "a&;#39l"
    total = 0
    for n in range(7):
        for tup in itertools.product(alpha, repeat=n):
            s = "".join(tup)
            want = ref_unescape(s)
            assert perf3.unescape_html(s) == want, ("ext", s, perf3.unescape_html(s), want)
            assert perf3._unescape_html_ctypes(s) == want, ("ctypes", s)
            assert perf3.unescape_html_bytes(s) == want.encode("utf-8"), ("bytes", s)
            total += 1
    # 随机 fuzz：ASCII 混合（含全部实体字符）+ 多字节
    rng = random.Random(20261211)
    alphabet = list("abcXYZ019 ,.-_/") + list("&;#amp ltqox\"'<>") + ["中", "文", "😀"]
    for _ in range(3000):
        n = rng.randrange(0, 4000)
        s = "".join(rng.choice(alphabet) for _ in range(n))
        want = ref_unescape(s)
        assert perf3.unescape_html(s) == want, "ext mismatch: %r" % s
        assert perf3._unescape_html_ctypes(s) == want, "ctypes mismatch: %r" % s
        assert perf3.unescape_html_bytes(s.encode("utf-8")) == want.encode("utf-8"), "bytes"
    print(f"exhaustive {total} strings + 3000 fuzz (ext == ctypes == reference): PASS")


def test_roundtrip():
    rng = random.Random(42)
    alphabet = list("abc&<>\"' ;#") + ["标", "题", "😀"]
    for n in [0, 1, 2, 9, 100, 2400, 5000]:
        s = "".join(rng.choice(alphabet) for _ in range(n))
        esc = ref_escape_five(s)                 # 模拟前端五实体上报
        assert perf3.unescape_html(esc) == s, "roundtrip ext n=%d" % n
        assert perf3._unescape_html_ctypes(esc) == s, "roundtrip ctypes n=%d" % n
        assert perf3.unescape_html_bytes(esc) == s.encode("utf-8")
    # 五个规范实体与标准库 html.unescape 一致
    for ent, ch in FIVE:
        assert html.unescape(ent) == ch, ent
        assert perf3.unescape_html(ent) == html.unescape(ent)
    # 确定性大夹具往返
    for n in (2400, 720000):
        s = make_reported(n)
        assert perf3.unescape_html(s) == ref_unescape(s)
        assert perf3.unescape_html(ref_escape_five(ref_unescape(s))) == ref_unescape(s)
    print("round-trip (five-entity report -> original, incl. UTF-8): PASS")


def test_identity_when_no_entity():
    ext = perf3._load_unescape_ext()
    assert ext is not None, "CPython 扩展 _p3unescape 未构建（make 应构建它）"
    plains = ["", "a", "hello world", "z" * 2400, "中文上报模板，没有实体字符。" * 10]
    for s in plains:
        assert perf3.unescape_html(s) == s
        assert perf3.unescape_html(s) is s, "ext must return the same object"
        assert perf3._unescape_html_ctypes(s) == s
        b = s.encode("utf-8")
        assert perf3.unescape_html_bytes(b) == b
        assert perf3.unescape_html_bytes(b) is b, "bytes identity"
    # 含 '&' 但不构成实体的串也走身份分支（长度不变）
    for s in ["a & b", "&&&", "&a", "&amp", "x&y&z"]:
        assert perf3.unescape_html(s) == s
        assert perf3.unescape_html(s) is s
    print("no-entity identity (str/bytes, same object on ext): PASS")


def test_ext_and_ctypes_agree():
    ext = perf3._load_unescape_ext()
    rng = random.Random(7)
    for n in [0, 1, 16, 17, 100, 2400, 100000]:
        s = make_reported(n) if n in (2400, 100000) else \
            "".join(rng.choice("ab&;#39ltq\"'<> cdef") for _ in range(n))
        a = ext.unescape_html_str(s)
        b = perf3._unescape_html_ctypes(s)
        assert a == b == ref_unescape(s), n
        assert ext.unescape_html_bytes(s) == perf3._unescape_html_bytes_ctypes(s.encode())
    print(f"extension ({ext.__name__}) and ctypes path agree: PASS")


def test_memory_ratio_bound():
    # 题面：峰值内存不超过输出的 1.2 倍。tracemalloc 包住产品入口
    # perf3.unescape_html（扩展 ASCII 直写路径：调用期唯一堆块是结果 str）。
    for n in (2400, 720_000, 1_000_000):
        s = make_reported(n)
        out = perf3.unescape_html(s)           # 预热 / 确认正确
        assert out == ref_unescape(s)
        tracemalloc.start(10)
        out = perf3.unescape_html(s)
        _, peak = tracemalloc.get_traced_memory()
        tracemalloc.stop()
        out_bytes = len(out.encode("ascii"))
        ratio = peak / out_bytes
        print(f"  product unescape n={n:8d} out_chars={len(out):8d} "
              f"peak_pyheap={peak:9d} ratio_peak/out={ratio:.4f} (<=1.2)")
        assert ratio <= 1.2, (n, ratio)
    print("peak memory <= 1.2x output (tracemalloc product entry): PASS")


def test_length_api():
    s = "&amp;&lt;&gt;&quot;&#39;" * 120  # 块长 24，共 2880 字符，五实体各 120 次
    assert len(s) == 2880
    out = perf3.unescape_html(s)
    want = ref_unescape(s)
    assert out == want
    data = s.encode("ascii")
    need = perf3._LIB.p3_unescape_html_len_n(data, len(data))
    assert need == len(out)
    assert len(perf3.unescape_html_bytes(s)) == len(want.encode("ascii"))
    assert perf3._LIB.p3_unescape_html_has_n(data, len(data)) != 0
    plain = b"abc" * 100
    assert perf3._LIB.p3_unescape_html_len_n(plain, len(plain)) == len(plain)
    print("length/has API agrees with actual output: PASS")


def main():
    print("unescape extension:", perf3._load_unescape_ext())
    test_five_entities_and_fixed()
    test_exhaustive_and_fuzz()
    test_roundtrip()
    test_identity_when_no_entity()
    test_ext_and_ctypes_agree()
    test_length_api()
    test_memory_ratio_bound()
    print("\nTEST_UNESCAPE_PY ALL PASS")


if __name__ == "__main__":
    main()
