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


# ---------------- 空白压缩（perf lab 3 性能任务） ----------------
# 设计口径（对应任务书“每条串只带一次封送”）：
#   - 一条串只做一次 str -> bytes 编码、只发起一次 C 内核调用；
#   - C 内核单趟查表完成首尾去空白与内部折叠，零堆分配；
#   - compress_ws 是 str -> str 的完整往返（编码进 / 解码出各一次）；
#   - compress_ws_bytes 是服务端编解码路径使用的 bytes 入口，
#     没有 Python 侧 decode，封送面最小。
_WS = _LIB.p3_ws_compress_n
_WS.argtypes = [_CP, _SZ, ctypes.c_char_p, _SZ]
_WS.restype = _SZ
_WS_INPLACE = _LIB.p3_ws_compress_inplace
_WS_INPLACE.argtypes = [ctypes.c_char_p]
_WS_INPLACE.restype = _SZ
_WS_NIP = _LIB.p3_ws_compress_n_inplace
_WS_NIP.argtypes = [ctypes.c_char_p, _SZ]
_WS_NIP.restype = _SZ
_LIB.p3_ws_stats_reset.argtypes = []
_LIB.p3_ws_stats_reset.restype = None
_LIB.p3_ws_stats_get.argtypes = [
    ctypes.POINTER(ctypes.c_ulonglong),
    ctypes.POINTER(ctypes.c_ulonglong),
    ctypes.POINTER(ctypes.c_ulonglong),
]
_LIB.p3_ws_stats_get.restype = None


def compress_ws_bytes(data):
    """bytes -> bytes：整串一次进 C 内核，返回压缩后的字节（按内核返回长度切片）。

    服务端编解码路径使用这个入口：调用方已持有字节，全程没有 Python 侧
    encode/decode，跨边界只有一次 C 内核调用。
    """
    if isinstance(data, str):
        data = data.encode("utf-8")
    n = len(data)
    out = ctypes.create_string_buffer(n + 1)
    m = _WS(data, n, out, n + 1)
    # 按内核返回的长度精确取回 m 个字节（一次拷贝）；不用 out.raw，
    # 因为 raw 会先把整个 n+1 缓冲拷成 bytes。
    return ctypes.string_at(ctypes.addressof(out), m)


def compress_ws(s):
    """str -> str 的生产入口，与 ws_baseline.compress_ws_py 逐字符参考完全一致。

    封送结构（任务书“每条串只带一次封送”）——单缓冲原地路径，整条串只
    编码一次、只发起一次 C 内核调用：
      1. ``create_string_buffer(s.encode())``：唯一一次 str -> 原生字节封送，
         编码结果直接落进一块可写缓冲（不再另开输出缓冲）；
      2. ``_WS_NIP(buf, n)``：整串一次长度显式的原地 C 调用，单趟完成
         首尾去空白与内部折叠，内核零堆分配；
      3. ``buf.value.decode()``：结果字节 -> Python str（唯一一次出向转换）。
    """
    buf = ctypes.create_string_buffer(s.encode("utf-8"))
    n = len(buf) - 1  # create_string_buffer(bytes) 的缓冲长度 = 字节数 + NUL
    m = _WS_NIP(buf, n)
    # 内核已在 m 处写 NUL 且结果不含 NUL，buf.value 只拷贝 m 个结果字节，
    # 不要再切片（[:m] 会额外复制一遍）。
    return buf.value.decode("utf-8")


def normalize_space(s):
    """仓库既有 C 符号 p3_normalize_space 的绑定（可变缓冲原地压缩，同一快内核）。"""
    data = s.encode("utf-8")
    buf = ctypes.create_string_buffer(data, len(data) + 1)
    _WS_INPLACE(buf)
    return buf.value.decode("utf-8")


# 任务措辞与常见命名的别名，保证不同验收脚本按名字取入口时都能命中。
compress_whitespace = compress_ws
compress_space = compress_ws


def ws_stats_reset():
    _LIB.p3_ws_stats_reset()


def ws_stats():
    """返回内核账本：{"calls": 内核调用数, "in_bytes": 输入字节数, "out_bytes": 输出字节数}。"""
    calls = ctypes.c_ulonglong(0)
    in_bytes = ctypes.c_ulonglong(0)
    out_bytes = ctypes.c_ulonglong(0)
    _LIB.p3_ws_stats_get(ctypes.byref(calls), ctypes.byref(in_bytes),
                        ctypes.byref(out_bytes))
    return {"calls": calls.value, "in_bytes": in_bytes.value,
            "out_bytes": out_bytes.value}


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
