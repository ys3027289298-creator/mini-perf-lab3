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

# ---- 居中补字符（perf-lab3 性能任务） ----
# 状态码与 include/p3_center.h 一致
P3_CTR_OK = 0
P3_CTR_ENOSPC = 1
P3_CTR_EOM = 2

_LIB.p3_center_n.argtypes = [_CP, _SZ, _SZ, ctypes.c_char, ctypes.c_void_p,
                             _SZ, ctypes.POINTER(_SZ)]
_LIB.p3_center_n.restype = ctypes.c_int
_LIB.p3_center_length.argtypes = [_SZ, _SZ]
_LIB.p3_center_length.restype = _SZ
_LIB.p3_center_alloc.argtypes = [_CP, _SZ, _SZ, ctypes.c_char,
                                 ctypes.POINTER(ctypes.c_void_p),
                                 ctypes.POINTER(_SZ)]
_LIB.p3_center_alloc.restype = ctypes.c_int
_LIB.p3_center_free.argtypes = [ctypes.c_void_p]
_LIB.p3_center_free.restype = None
# 仓库基线（原地接口的慢实现），供同机对照
_LIB.p3_center.argtypes = [ctypes.c_char_p, _SZ, ctypes.c_char]
_LIB.p3_center.restype = _SZ


def _fill_byte(fill):
    if isinstance(fill, str):
        fill = fill.encode()
    if not isinstance(fill, (bytes, bytearray)) or len(fill) != 1:
        raise ValueError("fill 必须是单字节（bytes/str 长度 1）")
    return bytes(fill)


def center(data, width, fill=b" "):
    """把 data 居中到宽度 width，不足处填 fill（默认空格），返回 bytes。

    语义（五条硬约束）：
      - len(data) < width 时结果总长 == width；
      - 左右填充数之差 <= 1，奇数个填充时左边多一个；
      - len(data) > width 时原样返回，绝不截断；
      - width == 0 且 data 为空时返回空串（b""）。
    输入可以是 bytes/bytearray（可含内嵌 NUL），全程只读；
    内部走 p3_center_alloc，按精确输出长度 + 1 分配唯一一块 C 缓冲。
    """
    if not isinstance(data, (bytes, bytearray)):
        raise TypeError("center 需要 bytes 输入")
    if width < 0:
        raise ValueError("width 不能为负")
    raw = bytes(data)
    fill = _fill_byte(fill)
    ptr = ctypes.c_void_p()
    k = _SZ(0)
    rc = _LIB.p3_center_alloc(raw, len(raw), width, fill,
                              ctypes.byref(ptr), ctypes.byref(k))
    if rc == P3_CTR_EOM:
        raise MemoryError("居中补字符分配输出缓冲失败")
    if rc != P3_CTR_OK:
        raise RuntimeError("p3_center_alloc 失败，rc=%d" % rc)
    try:
        return ctypes.string_at(ptr, k.value)
    finally:
        _LIB.p3_center_free(ptr)


def center_into(data, width, fill, buf):
    """把居中结果写入调用方提供的 bytearray（复用缓冲，零额外分配）。

    返回写入字节数 k = max(len(data), width)；buf 必须至少有 k+1 字节
    （可先用 p3_center_length 口径 max(n, width) 预算）。容量不足抛
    BufferError。
    """
    if not isinstance(data, (bytes, bytearray)):
        raise TypeError("center_into 需要 bytes 输入")
    raw = bytes(data)
    fill = _fill_byte(fill)
    cap = len(buf)
    arr = (ctypes.c_ubyte * cap).from_buffer(buf) if cap else None
    k = _SZ(0)
    out_ptr = ctypes.addressof(arr) if arr is not None else None
    rc = _LIB.p3_center_n(raw, len(raw), width, fill, out_ptr, cap,
                          ctypes.byref(k))
    if rc == P3_CTR_ENOSPC:
        raise BufferError("输出缓冲不足：需要 %d 字节" % (k.value + 1))
    if rc != P3_CTR_OK:
        raise RuntimeError("p3_center_n 失败，rc=%d" % rc)
    return k.value


def center_legacy(s, width, fill=b" "):
    """仓库基线 p3_center（原地、逐字节）的薄封装，仅用于对照基准。

    注意：基线约定与新模块不同——奇数个填充时右边多一个。
    """
    if isinstance(s, str):
        s = s.encode()
    fill = _fill_byte(fill)
    n = len(s)
    size = max(n, width) + 1
    buf = _alloc(size)
    buf.value = s
    k = _LIB.p3_center(buf, width, fill)
    return buf.raw[:k]
