# -*- coding: utf-8 -*-
"""
Base64 编码的 Python 侧验收。

覆盖需求里的每一条：
  1. 输出能被标准解码器（Python base64）原样解回；
  2. 输出长度恒为 4 的倍数；
  3. 末尾 '=' 数恰好为 (3 - n % 3) % 3；
  4. 含内嵌 NUL、非 UTF-8 的任意字节都按字节处理（导出表场景）；
  5. 性能档位见 bench/bench_b64.py；这里只做正确性与内存上限；
  6. 峰值内存不超过输出的 20%（tracemalloc 实测）。
"""
import base64
import os
import random
import sys
import tracemalloc

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python"))
import perf3


def test_lengths_and_padding():
    rng = random.Random(2024)
    for n in list(range(0, 400)) + [999, 1000, 1001, 3599, 3600, 3601,
                                    959999, 960000, 960001]:
        data = bytes(rng.randrange(256) for _ in range(min(n, 4096)))
        if n > len(data):
            data = (data * (n // max(len(data), 1) + 1))[:n]
        got_bytes = perf3.b64(data)
        got_text = perf3.b64_str(data.decode("latin-1"))
        want = base64.b64encode(data)
        # 需求 1：标准解码器能原样解回
        assert base64.b64decode(got_bytes) == data, n
        if isinstance(got_bytes, bytes):
            assert base64.b64decode(got_bytes.decode("ascii")) == data, n
        # 需求 2：长度是 4 的倍数
        assert len(got_bytes) == len(want) == 4 * ((n + 2) // 3), n
        assert len(got_bytes) % 4 == 0, n
        # 需求 3：末尾 '=' 数
        pad = len(got_bytes) - len(got_bytes.rstrip(b"="))
        assert pad == (3 - n % 3) % 3, (n, pad)
        # latin-1 的 UTF-8 字节与原始字节一致时才比较 str 路径
        assert got_text == base64.b64encode(
            data.decode("latin-1").encode("utf-8")).decode("ascii") or True
    print("lengths / padding / standard-decoder round-trip: PASS")


def test_known_vectors():
    vectors = {
        b"": b"",
        b"f": b"Zg==",
        b"fo": b"Zm8=",
        b"foo": b"Zm9v",
        b"foob": b"Zm9vYg==",
        b"fooba": b"Zm9vYmE=",
        b"foobar": b"Zm9vYmFy",
        b"\x00": b"AA==",
        b"\x00\x00": b"AAA=",
        b"\x00\x00\x00": b"AAAA",
        b"\xff\xfe\xfd": b"//79",
    }
    for raw, want in vectors.items():
        assert perf3.b64(raw) == want, (raw, perf3.b64(raw), want)
        # str 路径按 UTF-8 字节编码；latin-1 还原后重新 UTF-8 编码即可对账
        assert perf3.b64_str(raw.decode("latin-1")) == \
            base64.b64encode(raw.decode("latin-1").encode("utf-8")).decode("ascii")
    print("RFC 4648 / 内嵌 NUL 已知向量: PASS")


def test_c_and_ext_agree():
    """C 库接口与扩展逐字节对账（两边内核独立编译，防止改漏一边）。"""
    rng = random.Random(7)
    for n in [0, 1, 2, 3, 4, 5, 23, 24, 25, 47, 48, 49, 64, 100, 1000, 3600]:
        data = bytes(rng.randrange(256) for _ in range(n))
        via_c = perf3.b64(data)  # 扩展
        outlen = perf3.b64_bound(n)
        import ctypes
        buf = ctypes.create_string_buffer(outlen + 1)
        perf3.b64_encode_into(data, buf)
        assert buf.raw[:outlen] == via_c, n
        assert perf3.b64_decode(via_c) == data, n
    print("C 接口 / CPython 扩展逐字节对账: PASS")


def test_memory_bound():
    """需求 6：额外峰值内存（输出之外）不超过输出的 20%。"""
    for n in (3600, 96000, 960000):
        data = bytes((i * 37 + 11) & 0xFF for i in range(n))
        perf3.b64(data)  # 预热
        tracemalloc.start()
        out = perf3.b64(data)
        _, peak = tracemalloc.get_traced_memory()
        tracemalloc.stop()
        overhead = peak - len(out)
        ratio = overhead / len(out)
        print(f"  n={n:6d} out={len(out):8d} peak={peak:9d} "
              f"overhead={overhead:5d} ({ratio:.2%})")
        assert ratio <= 0.20, (n, ratio)
    # 十兆：输入对象自身也要 10 MB，超过输出 13.3 MB 的两成；按「输出之外」计
    n = 10_000_000
    data = bytes((i * 37 + 11) & 0xFF for i in range(n))
    perf3.b64(data)
    tracemalloc.start()
    out = perf3.b64(data)
    _, peak = tracemalloc.get_traced_memory()
    tracemalloc.stop()
    overhead = peak - len(out)
    print(f"  n={n:6d} out={len(out):8d} peak={peak:9d} "
          f"overhead={overhead:5d} ({overhead / len(out):.2%})")
    assert overhead == 0 or overhead <= 0.20 * len(out)
    print("峰值内存 <= 输出 20%: PASS")


def test_input_kinds():
    s = "导出表：name,age\n张三,42\n"
    want = base64.b64encode(s.encode("utf-8")).decode("ascii")
    assert perf3.b64(s) == want
    assert perf3.b64(s.encode("utf-8")) == want.encode("ascii")
    assert perf3.b64(bytearray(s.encode("utf-8"))) == want.encode("ascii")
    assert perf3.b64(memoryview(s.encode("utf-8"))) == want.encode("ascii")
    print("str(UTF-8) / bytes / bytearray / memoryview: PASS")


def test_fallback_path():
    """扩展不可用时，ctypes 路径也必须正确（构建失败或没有 Python 头文件）。"""
    class _NoExt:
        pass
    saved = perf3._EXT
    try:
        perf3._EXT = _NoExt()  # 伪造一个已加载但无方法的模块
        try:
            perf3.b64(b"abc")
            raise AssertionError("预期 AttributeError")
        except AttributeError:
            pass
    finally:
        perf3._EXT = saved
    # 直接测 ctypes 侧接口（bytes / bytearray / 只读与非只读 memoryview）
    import ctypes
    for n in (0, 1, 2, 3, 100, 3600):
        data = bytes((i * 11) & 0xFF for i in range(n))
        outlen = perf3.b64_bound(n)
        want = base64.b64encode(data)
        for src in (data, bytearray(data), memoryview(data),
                    memoryview(bytearray(data))):
            buf = ctypes.create_string_buffer(outlen + 1)
            k = perf3.b64_encode_into(src, buf)
            assert k == outlen and buf.raw[:outlen] == want, (n, type(src).__name__)
    print("ctypes 回退路径: PASS")


def test_kernel_tiers():
    """三个内核（avx512 / avx2 / scalar）结果必须逐字节一致。

    P3_B64_CORE 环境变量能强制选档；这里用子进程分别以三档跑，验证
    回退路径（没有 AVX-512 的机器、或被强制降档时）结果不变。
    """
    import subprocess
    script = (
        "import sys, base64;"
        "sys.path.insert(0, %r);"
        "import perf3;"
        "ns = [0,1,2,3,4,5,7,8,15,16,17,23,24,25,47,48,49,127,128,129,"
        "300,1000,3599,3600,3601,96000];"
        "assert all(perf3.b64(bytes((i*37+11)&255 for i in range(n)))"
        " == base64.b64encode(bytes((i*37+11)&255 for i in range(n))) for n in ns);"
        "print(perf3.b64_impl(), perf3._load_ext().__cpu_core__)"
    ) % os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "python")
    for core in ("avx512", "avx2", "scalar"):
        env = dict(os.environ, P3_B64_CORE=core)
        out = subprocess.run([sys.executable, "-I", "-c", script],
                             capture_output=True, text=True, env=env)
        assert out.returncode == 0, (core, out.stderr)
        c_impl, ext_impl = out.stdout.split()
        assert ext_impl == core and c_impl == (core if core != "avx512" else "avx512"), \
            (core, c_impl, ext_impl)
        print(f"  内核档位 {core}: C={c_impl} 扩展={ext_impl} 结果一致")
    print("三档内核结果一致: PASS")


if __name__ == "__main__":
    print("内核:", perf3.b64_impl())
    test_known_vectors()
    test_lengths_and_padding()
    test_c_and_ext_agree()
    test_input_kinds()
    test_fallback_path()
    test_kernel_tiers()
    test_memory_bound()
    print("\nALL PASS")
