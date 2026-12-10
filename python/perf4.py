# -*- coding: utf-8 -*-
"""perf4 的 ctypes 绑定：高性能词反转 + 空白归一化。

内核见 src/perf4.c（位图 + 空白位间隙遍历）。本模块提供：
  - reverse_words_bytes(bytes) -> bytes   出参版，零拷贝传入输入指针
  - reverse_words(str) -> str              UTF-8 便捷版
  - reverse_words_inplace(bytearray) -> int 原地版（缓冲需 n+1 字节），零结果外缓冲
  - bench_core(bytes, iters) -> float      C 内紧凑循环批量计时（纳秒），
                                           循环在 C 内完成，不含逐次 Python 封送
  - tier() -> str                          编译档位
"""
import ctypes
import os
import threading

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)

_LIB = None
for cand in (os.path.join(_ROOT, "build", "plain", "libperf4.so"),
             os.path.join(_ROOT, "build", "asan", "libperf4.so")):
    if os.path.exists(cand):
        _LIB = ctypes.CDLL(cand)
        break
if _LIB is None:
    raise RuntimeError("找不到 libperf4.so，先在仓库根目录执行 make perf4")

_SZ = ctypes.c_size_t
_DBL = ctypes.c_double
_CHARP = ctypes.c_char_p
_PTRCHAR = ctypes.POINTER(ctypes.c_char)

_LIB.p4_reverse_words.argtypes = [_CHARP, _SZ, _CHARP, _SZ]
_LIB.p4_reverse_words.restype = _SZ
_LIB.p4_reverse_words_inplace.argtypes = [_PTRCHAR, _SZ]
_LIB.p4_reverse_words_inplace.restype = _SZ
_LIB.p4_bench_reverse.argtypes = [_CHARP, _SZ, _CHARP, _SZ,
                                  ctypes.POINTER(_SZ)]
_LIB.p4_bench_reverse.restype = _DBL
_LIB.p4_bench_inplace.argtypes = [_CHARP, _SZ, _CHARP, _SZ,
                                   ctypes.POINTER(_SZ)]
_LIB.p4_bench_inplace.restype = _DBL
_LIB.p4_impl_tier.argtypes = []
_LIB.p4_impl_tier.restype = _CHARP
_LIB.p4_bitmap_bytes.argtypes = [_SZ]
_LIB.p4_bitmap_bytes.restype = _SZ


def tier():
    return _LIB.p4_impl_tier().decode()


def bitmap_bytes(n):
    return _LIB.p4_bitmap_bytes(n)


# 每线程一个可复用输出缓冲：服务端按请求反复反转同量级串时，
# 省去每次 create_string_buffer 的 malloc/清零；返回的 bytes 是独立拷贝。
_tls = threading.local()


def _reusable_out(n):
    need = n + 1
    buf = getattr(_tls, "out", None)
    size = getattr(_tls, "out_size", 0)
    if buf is None or size < need:
        buf = ctypes.create_string_buffer(need)
        _tls.out = buf
        _tls.out_size = need
    return buf


def reverse_words_bytes(data, out=None):
    """对 bytes 做词序反转 + 空白归一化，返回新的 bytes。

    输入按显式长度传递（不依赖 NUL）。默认使用线程内复用的 n+1 输出缓冲
    （内核保证归一化后长度 <= n 并写结尾 NUL）；也可传入自己的 ctypes
    缓冲 `out`（至少 n+1 字节）。
    """
    if not isinstance(data, (bytes, bytearray, memoryview)):
        raise TypeError("data 必须是 bytes-like")
    data = bytes(data)
    n = len(data)
    if out is None:
        out = _reusable_out(n)
    rc = _LIB.p4_reverse_words(data, n, out, n + 1)
    if rc == _SZ(-1).value or rc > n:
        raise RuntimeError("p4_reverse_words 失败 rc=%r n=%d" % (rc, n))
    return ctypes.string_at(out, rc)


def reverse_words(s):
    """str 便捷版：按 UTF-8 字节处理（空白为 ASCII；多字节字符原样保留）。"""
    if not isinstance(s, str):
        raise TypeError("s 必须是 str")
    return reverse_words_bytes(s.encode("utf-8")).decode("utf-8")


def reverse_words_inplace(buf, n):
    """在 bytearray 上原地反转，返回新长度。

    n 是逻辑串长度；buf 长度必须 >= n+1（内核会在结果末尾写 NUL）。
    典型用法：b = bytearray(data); b.append(0);
              L = reverse_words_inplace(b, len(data)); result = bytes(b[:L])。
    """
    if not isinstance(buf, bytearray):
        raise TypeError("buf 必须是 bytearray")
    if len(buf) < n + 1:
        raise ValueError("buf 至少要有 n+1 字节（含结尾 NUL 空间）")
    arr = (ctypes.c_char * len(buf)).from_buffer(buf)
    rc = _LIB.p4_reverse_words_inplace(arr, n)
    if rc == _SZ(-1).value:
        raise RuntimeError("p4_reverse_words_inplace 失败")
    return rc


def reverse_words_bytearray(data):
    """返回 (bytearray 工作缓冲, 结果长度)；调用方可用 bytes(buf[:L]) 取结果。

    只分配一个 n+1 的 bytearray（即工作串本身），没有额外输出缓冲。
    """
    data = bytes(data)
    buf = bytearray(data)
    buf.append(0)
    L = reverse_words_inplace(buf, len(data))
    return buf, L


def bench_core(data, iters):
    """在 C 内把 p4_reverse_words 跑 iters 次，返回总纳秒（含每次位图/拷贝）。

    输入 data 与输出缓冲在循环外固定，模拟热串重复反转；这是题目
    “一次反转耗时”的内核级度量口径。
    """
    data = bytes(data)
    n = len(data)
    out = ctypes.create_string_buffer(n + 1)
    check = _SZ(0)
    ns = _LIB.p4_bench_reverse(data, n, out, iters, ctypes.byref(check))
    return ns, check.value
