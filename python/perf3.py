# -*- coding: utf-8 -*-
"""ctypes 绑定。

去空白（trim / trim_len）优先使用 python/perf3_native.c 编译出的 CPython
扩展（make 会放在 build/<mode>/ 下，这里直接按扩展后缀查找，不依赖导入路径）；
没有扩展时退回下面的 ctypes 零拷贝实现，语义完全相同。
"""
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

try:
    import perf3_native as _native
except ImportError:
    _native = None

if _native is None:
    # 不依赖 sys.path（bench/test 用 -I 运行时不读 PYTHONPATH），
    # 直接在 build/<mode>/ 下按扩展后缀找。
    import glob
    import importlib.util

    for _cand in (os.path.join(_ROOT, "build", "plain", "perf3_native*"),
                  os.path.join(_ROOT, "build", "asan", "perf3_native*")):
        for _so in glob.glob(_cand):
            if _so.endswith((".so", ".pyd")):
                _spec = importlib.util.spec_from_file_location("perf3_native", _so)
                _mod = importlib.util.module_from_spec(_spec)
                _spec.loader.exec_module(_mod)
                _native = _mod
                break
        if _native is not None:
            break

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


class _TrimSpan(ctypes.Structure):
    _fields_ = [("start", ctypes.c_size_t), ("end", ctypes.c_size_t)]


# CPython 的 str 对象内部缓存着一份 UTF-8 表示（PEP 393）。
# PyUnicode_AsUTF8 返回该缓存的地址，不复制、不分配（首次调用时若还没有
# 缓存，CPython 会就地生成一次，之后一直复用）。
# 单参数版本比 AsUTF8AndSize 少一次 ctypes 的参数打包；长度由 C 侧重新求。
_AsUTF8 = ctypes.pythonapi.PyUnicode_AsUTF8
_AsUTF8.argtypes = [ctypes.py_object]
_AsUTF8.restype = ctypes.c_void_p
_FromStringAndSize = ctypes.pythonapi.PyUnicode_FromStringAndSize
_FromStringAndSize.argtypes = [ctypes.c_void_p, ctypes.c_ssize_t]
_FromStringAndSize.restype = ctypes.py_object


def trim(s):
    """去空白后的串。空白定义同 C 语言环境的 isspace：空格与 \\t\\n\\v\\f\\r。
    结果与只截取中间那段逐字符一致；全空白串返回空串；
    原位置之外的内容不参与结果（只按边界构造中间段）。"""
    if _native is not None:
        return _native.trim(s)
    return _ctypes_trim(s)


def trim_len(s):
    """去空白后的长度，按 Python str 的字符数计。"""
    if _native is not None:
        return _native.trim_len(s)
    if not s.isascii():
        return len(_ctypes_trim(s))
    ptr = _AsUTF8(s)                      # 纯 ASCII：字节数即字符数
    if not ptr:
        return len(_py_trim(s))
    return _LIB.p3_trim_len(ptr)


def _ctypes_trim(s):
    """纯 ctypes 的零拷贝路径。整串只过两次封送：
    1) 交给 C 的只有指针（CPython 现成的 UTF-8 缓冲，不复制内容）
    2) 只把中间段构造回 str（结果本身，必需的唯一一次内容复制）
    含孤立代理项等无法编码的字符串退回纯 Python 切片，语义不变。"""
    ptr = _AsUTF8(s)
    if not ptr:
        return _py_trim(s)
    sp = _LIB.p3_trim_span(ptr)
    length = sp.end - sp.start
    if not length:
        return ""
    return _FromStringAndSize(ptr + sp.start, length)


_TRIM_WS = " \t\n\v\f\r"


def _py_trim(s):
    b, e = 0, len(s)
    while b < e and s[b] in _TRIM_WS:
        b += 1
    while e > b and s[e - 1] in _TRIM_WS:
        e -= 1
    return s[b:e]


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
_LIB.p3_trim_span.argtypes = [ctypes.c_void_p]
_LIB.p3_trim_span.restype = _TrimSpan
_LIB.p3_trim_span_n.argtypes = [ctypes.c_void_p, _SZ]
_LIB.p3_trim_span_n.restype = _TrimSpan
_LIB.p3_trim_len.argtypes = [ctypes.c_void_p]
_LIB.p3_trim_len.restype = _SZ
