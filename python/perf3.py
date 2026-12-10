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

# ---- 严格百分号解码（perf-lab3 性能任务） ----
# 状态码与 include/p3_url_dec.h 一致
P3_URD_OK = 0
P3_URD_EINVAL = 1
P3_URD_ENOSPC = 2
P3_URD_EOM = 3

_LIB.p3_url_dec_decode.argtypes = [_CP, _SZ, ctypes.c_void_p, _SZ,
                                   ctypes.POINTER(_SZ)]
_LIB.p3_url_dec_decode.restype = ctypes.c_int
_LIB.p3_url_dec_length.argtypes = [_CP, _SZ]
_LIB.p3_url_dec_length.restype = _SZ
_LIB.p3_url_dec_alloc.argtypes = [_CP, _SZ, ctypes.POINTER(ctypes.c_void_p),
                                  ctypes.POINTER(_SZ)]
_LIB.p3_url_dec_alloc.restype = ctypes.c_int
_LIB.p3_url_dec_free.argtypes = [ctypes.c_void_p]
_LIB.p3_url_dec_free.restype = None
# 仓库基线（原样保留的慢实现），供同机加速比对照
_LIB.p3_url_decode.argtypes = [_CP, ctypes.c_char_p, _SZ]
_LIB.p3_url_decode.restype = _SZ


class UrlDecodeError(ValueError):
    """严格百分号解码失败：非法十六进制位或不成对的 '%'。"""


def url_decode_len(data: bytes) -> int:
    """只校验并返回精确输出长度；非法转义抛 UrlDecodeError。"""
    if not isinstance(data, (bytes, bytearray)):
        raise TypeError("url_decode_len 需要 bytes 输入")
    n = len(data)
    k = _LIB.p3_url_dec_length(bytes(data), n)
    if k == (1 << (8 * ctypes.sizeof(ctypes.c_size_t))) - 1:
        raise UrlDecodeError("非法百分号转义：'%' 后必须紧跟两个十六进制字符")
    return k


def url_decode(data: bytes) -> bytes:
    """严格百分号解码，返回与原始串逐字节一致的 bytes。

    任何 '%' 后不是两个十六进制字符、或 '%' 不成对，都抛 UrlDecodeError。
    内部走 p3_url_dec_alloc：先探路得到精确输出长度，再按 k+1 字节分配
    唯一一块输出缓冲（额外内存 ≈ 输出本身 + 1），解码后拷贝为 bytes 并
    释放 C 缓冲；输入 bytes 全程只读。
    """
    if not isinstance(data, (bytes, bytearray)):
        raise TypeError("url_decode 需要 bytes 输入")
    raw = bytes(data)
    n = len(raw)
    ptr = ctypes.c_void_p()
    k = _SZ(0)
    rc = _LIB.p3_url_dec_alloc(raw, n, ctypes.byref(ptr), ctypes.byref(k))
    if rc == P3_URD_EINVAL:
        raise UrlDecodeError("非法百分号转义：含非十六进制字符或 '%' 不成对")
    if rc == P3_URD_ENOSPC:
        raise MemoryError("百分号解码输出缓冲不足")
    if rc == P3_URD_EOM:
        raise MemoryError("百分号解码分配输出缓冲失败")
    if rc != P3_URD_OK:
        raise RuntimeError("p3_url_dec_alloc 失败，rc=%d" % rc)
    try:
        return ctypes.string_at(ptr, k.value)
    finally:
        _LIB.p3_url_dec_free(ptr)


def url_decode_into(data: bytes, buf: bytearray) -> int:
    """把严格解码结果写入调用方提供的 bytearray（零额外分配热路径）。

    返回写入字节数；buf 必须至少能容纳输出长度（可先用 url_decode_len）。
    非法转义抛 UrlDecodeError。供批量/复用缓冲场景使用。
    """
    if not isinstance(data, (bytes, bytearray)):
        raise TypeError("url_decode_into 需要 bytes 输入")
    raw = bytes(data)
    n = len(raw)
    cap = len(buf)
    arr = (ctypes.c_ubyte * cap).from_buffer(buf) if cap else None
    k = _SZ(0)
    out_ptr = ctypes.addressof(arr) if arr is not None else None
    rc = _LIB.p3_url_dec_decode(raw, n, out_ptr, cap, ctypes.byref(k))
    if rc == P3_URD_EINVAL:
        raise UrlDecodeError("非法百分号转义：含非十六进制字符或 '%' 不成对")
    if rc == P3_URD_ENOSPC:
        raise BufferError("输出缓冲不足：需要 %d 字节" % url_decode_len(raw))
    if rc != P3_URD_OK:
        raise RuntimeError("p3_url_dec_decode 失败，rc=%d" % rc)
    return k.value


def url_decode_legacy(data: bytes) -> bytes:
    """仓库基线 p3_url_decode 的薄封装（lenient 旧语义），仅用于对照基准。"""
    raw = bytes(data)
    buf = _alloc(len(raw) + 1)
    k = _LIB.p3_url_decode(raw, buf, len(raw) + 1)
    return buf.raw[:k]
