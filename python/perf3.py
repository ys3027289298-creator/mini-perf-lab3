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


def strchr(s, ch):
    """返回字符 ch 在 s 中第一次出现的**字节偏移**；不存在返回 -1。

    s 接受 str（按 UTF-8 编码成字节）或 bytes/bytearray。
    ch 接受：单字符 str（按 UTF-8 编码）、0..255 的 int（字节值）、
    或 bytes/bytearray（单字节走 C 的 p3_strchr 快速路径；多字节字符
    按字节序列做首次定位）。

    位置口径永远是字节偏移，不是 Python 的字符序号：例如 "ééx".encode()
    里 'x' 的字符序号是 2，字节偏移是 4（两个两字节字符各占 2 字节）。
    """
    if isinstance(s, str):
        sb = s.encode("utf-8")
    elif isinstance(s, (bytes, bytearray)):
        sb = bytes(s)
    else:
        raise TypeError("s 必须是 str 或 bytes，得到 %s" % type(s).__name__)

    if isinstance(ch, str):
        cb = ch.encode("utf-8")
    elif isinstance(ch, int) and not isinstance(ch, bool):
        if not 0 <= ch <= 0xFF:
            raise ValueError("字节字符值必须在 0..255 之间，得到 %r" % ch)
        cb = bytes((ch,))
    elif isinstance(ch, (bytes, bytearray)):
        cb = bytes(ch)
    else:
        raise TypeError("ch 必须是单字符 str、0..255 的 int 或 bytes，得到 %s"
                        % type(ch).__name__)

    if len(cb) == 0:
        raise ValueError("要查找的字符不能为空")
    if len(cb) == 1:
        return _LIB.p3_strchr(sb, cb[0])
    # 多字节字符（如 UTF-8 下的中文）：Python 的 bytes.find 是 C 级
    # 快速搜索，返回的同样是字节偏移；找不到时本身就返回 -1。
    return sb.find(cb)


# 题面措辞是“某个字符第一次出现的位置”，给一个同义入口方便按名字调用。
find_first_char = strchr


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
_LIB.p3_strchr.argtypes = [_CP, ctypes.c_int]
_LIB.p3_strchr.restype = ctypes.c_int
_LIB.p3_rle_encode.argtypes = [_CP, ctypes.c_char_p, _SZ]
_LIB.p3_rle_encode.restype = _SZ
_LIB.p3_hash_fnv.argtypes = [_CP]
_LIB.p3_hash_fnv.restype = ctypes.c_uint
