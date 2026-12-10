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


def glob_match(s, pat):
    # 一次 FFI 调用：入参封进、结果封出，整次匹配只过两次封送
    return bool(_LIB.p3_glob_match(s.encode(), pat.encode()))


def glob_match_rec(s, pat):
    # 递归回溯基准，仅供测试对照
    return bool(_LIB.p3_glob_match_rec(s.encode(), pat.encode()))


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
_LIB.p3_glob_match.argtypes = [_CP, _CP]
_LIB.p3_glob_match.restype = ctypes.c_int
_LIB.p3_glob_match_rec.argtypes = [_CP, _CP]
_LIB.p3_glob_match_rec.restype = ctypes.c_int
