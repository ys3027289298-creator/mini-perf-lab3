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


# ---- 高性能游程解码 ----
# 整批一次封送：C 内部单遍 增长解码 -> 精确收缩，返回 malloc 出来的缓冲，
# 拷成 bytes 后立即 free，C 侧最终内存紧贴输出（ratio <= 1.01）。
# 输入分两条路径：无内嵌 NUL 时走库函数原生分发直传 bytes（零拷贝快路径，
# 比 CFUNCTYPE 间接调用省约 0.5us）；含 NUL 时用 ubyte 指针显式缓冲
# （c_char_p 会在 NUL 处截断）。
_PU = ctypes.POINTER(ctypes.c_ubyte)
_psz = ctypes.POINTER(_SZ)
# 快路径：直接在库符号上挂原生 argtypes
_dec = _LIB.p3_rle_decode_alloc
_dec.argtypes = [ctypes.c_char_p, _SZ, _psz]
_dec.restype = ctypes.c_void_p
# 二进制路径：同一符号的 ubyte 原型独立入口
_sym = ctypes.cast(_dec, ctypes.c_void_p).value
_dec_bin = ctypes.CFUNCTYPE(ctypes.c_void_p, _PU, _SZ, _psz)(_sym)
_LIB.p3_rle_dst_len.argtypes = [_PU, _SZ]
_LIB.p3_rle_dst_len.restype = _SZ
# decode_n 挂原生快路径（c_char_p 直传）；含 NUL 的输入由 rle_decode_into 自行转 ubyte
_dec_into = _LIB.p3_rle_decode_n
_dec_into.argtypes = [ctypes.c_char_p, _SZ, _PU, _SZ]
_dec_into.restype = _SZ
_LIB.p3_free.argtypes = [ctypes.c_void_p]
_LIB.p3_free.restype = None
_LIB.p3_usable_size.argtypes = [ctypes.c_void_p]
_LIB.p3_usable_size.restype = _SZ
_BAD_LEN = ctypes.c_size_t(-1).value
# 输出长度参数对象复用，省掉每次调用的实例化
_out_len = _SZ(0)
_out_ref = ctypes.byref(_out_len)


def rle_decode(data):
    """整批 RLE 解码；data 为 bytes，返回 bytes。一次 C 调用、一次封送。"""
    if isinstance(data, str):
        data = data.encode()
    if b"\x00" in data:
        buf = ctypes.create_string_buffer(data, len(data))
        out_ptr = _dec_bin(ctypes.cast(buf, _PU), len(data), _out_ref)
    else:
        out_ptr = _dec(data, len(data), _out_ref)
    if not out_ptr:
        raise ValueError("RLE 输入格式非法")
    try:
        return ctypes.string_at(out_ptr, _out_len.value)
    finally:
        _LIB.p3_free(out_ptr)


def rle_dst_len(data):
    """只算解码后的长度，不解码、不分配。"""
    if isinstance(data, str):
        data = data.encode()
    buf = ctypes.create_string_buffer(data, len(data))
    got = _LIB.p3_rle_dst_len(ctypes.cast(buf, _PU), len(data))
    if got == _BAD_LEN:
        raise ValueError("RLE 输入格式非法")
    return got


def rle_decode_into(data, out_cap, out=None):
    """解码到预分配缓冲（服务端批量主路径：缓冲跨批次复用，零 malloc、零回拷）。

    data 为 bytes，out_cap 为缓冲容量；可传入复用的 ctypes 缓冲 out，
    不传则新建。返回 (bytes 视图, 缓冲对象)，缓冲由调用方保留复用时不要丢弃。
    无内嵌 NUL 走零拷贝直传；含 NUL 自动转 ubyte 缓冲。
    """
    if isinstance(data, str):
        data = data.encode()
    if out is None:
        out = ctypes.create_string_buffer(out_cap)
    optr = ctypes.cast(out, _PU)
    if b"\x00" in data:
        in_buf = ctypes.create_string_buffer(data, len(data))
        got = _LIB.p3_rle_decode_n(
            ctypes.cast(in_buf, _PU), len(data), optr, out_cap)
    else:
        got = _dec_into(data, len(data), optr, out_cap)
    if got == _BAD_LEN:
        raise ValueError("RLE 输入格式非法或缓冲不足")
    return out.raw[:got], out


def rle_decode_py(data):
    """纯 Python 参考实现，用于正确性对照与加速比基线。"""
    if isinstance(data, str):
        data = data.encode()
    out = bytearray()
    i, n = 0, len(data)
    while i < n:
        run = 0
        got = False
        while i < n and 48 <= data[i] <= 57:
            run = run * 10 + data[i] - 48
            i += 1
            got = True
        if not got or i >= n:
            raise ValueError("RLE 输入格式非法")
        out.extend(bytes([data[i]]) * run)
        i += 1
    return bytes(out)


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
