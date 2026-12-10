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

# ---- 快速百分号编码（长度显式，允许内嵌 NUL） ----
_LIB.p3_url_encode_fast.argtypes = [ctypes.c_char_p, _SZ, ctypes.c_char_p, _SZ]
_LIB.p3_url_encode_fast.restype = _SZ
_LIB.p3_url_decode_fast.argtypes = [ctypes.c_char_p, _SZ, ctypes.c_char_p, _SZ]
_LIB.p3_url_decode_fast.restype = _SZ
_LIB.p3_url_encoded_len.argtypes = [ctypes.c_char_p, _SZ]
_LIB.p3_url_encoded_len.restype = _SZ


def url_encode(data: bytes) -> bytes:
    """百分号编码：保留 A-Za-z0-9-_.~，其余转 %XX（大写）。支持内嵌 NUL。"""
    if not isinstance(data, (bytes, bytearray)):
        raise TypeError("url_encode 需要 bytes 输入")
    n = len(data)
    buf = _alloc(3 * n + 64)
    k = _LIB.p3_url_encode_fast(bytes(data), n, buf, 3 * n + 64)
    return buf.raw[:k]


def url_decode(data: bytes) -> bytes:
    """url_encode 的逆操作；非法 % 转义按字面保留。"""
    if not isinstance(data, (bytes, bytearray)):
        raise TypeError("url_decode 需要 bytes 输入")
    n = len(data)
    buf = _alloc(n + 1)
    k = _LIB.p3_url_decode_fast(bytes(data), n, buf, n + 1)
    return buf.raw[:k]


def url_encoded_len(data: bytes) -> int:
    """编码后所需字节数（不含结尾 NUL）。"""
    return _LIB.p3_url_encoded_len(bytes(data), len(data))
