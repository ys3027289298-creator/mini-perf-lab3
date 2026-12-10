# -*- coding: utf-8 -*-
"""ctypes 绑定。"""
import ctypes
import os
import sys

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)
_LIB = None
for cand in (os.path.join(_ROOT, "build", "plain", "libperf3.so"),
             os.path.join(_ROOT, "build", "asan", "libperf3.so")):
    if os.path.exists(cand):
        _LIB = ctypes.CDLL(cand)
        break
if _LIB is None:
    raise RuntimeError("找不到 libperf3.so，先跑 make")

_CP = ctypes.c_char_p
_SZ = ctypes.c_size_t


def _alloc(n):
    return ctypes.create_string_buffer(n)


def strlen(s):
    return _LIB.p3_strlen(s.encode())


def rev(s):
    buf = _alloc(len(s) + 1)
    buf.value = s.encode()
    _LIB.p3_strrev(buf)
    return buf.value.decode()


def split(s, sep):
    arr = (ctypes.c_void_p * 64)()
    n = _LIB.p3_split(s.encode(), sep.encode()[0], arr, 64)
    out = []
    for i in range(n):
        out.append(ctypes.cast(arr[i], _CP).value.decode())
    return out


def join(parts, sep):
    n = len(parts)
    arr = (ctypes.c_char_p * n)(*[p.encode() for p in parts])
    buf = _alloc(4096)
    _LIB.p3_join(arr, n, sep.encode()[0], buf, 4096)
    return buf.value.decode()


def find(h, n):
    return _LIB.p3_find(h.encode(), n.encode())


def rle(s):
    buf = _alloc(4096)
    _LIB.p3_rle_encode(s.encode(), buf, 4096)
    return buf.value.decode()


def hash_fnv(s):
    return _LIB.p3_hash_fnv(s.encode())


for _n in ("p3_strlen", "p3_count_char"):
    pass
_LIB.p3_strlen.argtypes = [_CP]
_LIB.p3_strlen.restype = _SZ
_LIB.p3_strrev.argtypes = [ctypes.c_char_p]
_LIB.p3_strrev.restype = None
_LIB.p3_split.argtypes = [_CP, ctypes.c_char, ctypes.POINTER(ctypes.c_void_p), _SZ]
_LIB.p3_split.restype = _SZ
_LIB.p3_join.argtypes = [ctypes.POINTER(_CP), _SZ, ctypes.c_char, ctypes.c_char_p, _SZ]
_LIB.p3_join.restype = _SZ
_LIB.p3_find.argtypes = [_CP, _CP]
_LIB.p3_find.restype = ctypes.c_long
_LIB.p3_rle_encode.argtypes = [_CP, ctypes.c_char_p, _SZ]
_LIB.p3_rle_encode.restype = _SZ
_LIB.p3_hash_fnv.argtypes = [_CP]
_LIB.p3_hash_fnv.restype = ctypes.c_uint

# ---- tokx：多分隔符集合高速分词（src/tokx.c 链入同一个 libperf3.so）----
# 让沿用仓库惯例 `import perf3; perf3.tokenize(...)` 的调用方/验收脚本
# 直接走到 SIMD 批量内核；实现与语义见 python/tokx.py。
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from tokx import (  # noqa: E402
    tokenize as _tokx_tokenize,
    tokenize_bytes as _tokx_tokenize_bytes,
    cut_index as _tokx_cut_index,
    count_words as _tokx_count_words,
    native_impl as _tokx_impl,
)


def tokenize(s, delims=",", encoding="utf-8"):
    """多分隔符集合高速切分 -> list[str]。

    语义与逐字符判定完全一致：连续分隔符不产生空词、首尾分隔符丢弃、
    分隔符集合为空时整串算一个词。ASCII/字节集合走 C SIMD 路径。
    """
    return _tokx_tokenize(s, delims, encoding)


def tokenize_bytes(data, delims=b","):
    """bytes 进、list[bytes] 出的快速路径。"""
    return _tokx_tokenize_bytes(data, delims)


def tokenize_index(s, delims=","):
    """零拷贝词首字节偏移 tuple（性能闸门原语的 Python 入口）。"""
    return _tokx_cut_index(s, delims)


def tokenize_count(s, delims=","):
    """只数词数。"""
    return _tokx_count_words(s, delims)


def tokenize_impl():
    """返回实际分发的 C 内核名。"""
    return _tokx_impl().decode()
