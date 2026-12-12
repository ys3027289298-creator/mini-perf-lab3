# -*- coding: utf-8 -*-
"""ctypes 绑定。"""
import ctypes
import os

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


def append(a, b):
    """返回两段字符串的拼接 a + b（bytes 进、bytes 出）。

    走 C 的 p3_append：长度按字节精确计算，memcpy 整段搬运，
    追加段长度为偶数/奇数/0 都逐字节正确，返回长度恰为两段之和。
    入参可为 str（按 UTF-8 编码）或 bytes/bytearray；内部缓冲区按
    len(a)+len(b)+1 分配，容量恰好容纳结果与终止符。
    """
    if isinstance(a, str):
        ab = a.encode("utf-8")
    elif isinstance(a, (bytes, bytearray)):
        ab = bytes(a)
    else:
        raise TypeError("append 的第一段需要 str 或 bytes")
    if isinstance(b, str):
        bb = b.encode("utf-8")
    elif isinstance(b, (bytes, bytearray)):
        bb = bytes(b)
    else:
        raise TypeError("append 的第二段需要 str 或 bytes")
    cap = len(ab) + len(bb) + 1
    buf = ctypes.create_string_buffer(cap)
    ctypes.memmove(buf, ab, len(ab))   # 原串就位，其余字节已清零（含终止符）
    ret = _LIB.p3_append(buf, cap, bb)
    return ctypes.string_at(ctypes.addressof(buf), ret)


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
_LIB.p3_append.argtypes = [ctypes.c_char_p, _SZ, _CP]
_LIB.p3_append.restype = _SZ
