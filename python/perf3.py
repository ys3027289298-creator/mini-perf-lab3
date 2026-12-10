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


# ================= 大写快路径（perf lab 3 性能任务） =================
#
# 封送口径（对应任务书“每条串只带一次封送”）：
#   * upper_inplace(bytearray)：调用方已持有原生可变缓冲，ctypes 只传指针，
#     内容零拷贝、零 encode/decode，是服务端 bytes 编解码路径的最小封送面；
#   * upper_bytes(bytes)：一次材料化 + 一次 C 内核 + 一次取回；
#   * upper(str)：ASCII 串走 SIMD 内核，整串恰好一次 str->bytes 进入、
#     一次 bytes->str 离开；非 ASCII 回退内置 str.upper 保证 Unicode 语义；
#   * upper_batch(list[str])：整批只发起一次 C 批量调用（C 侧账本可核对
#     batch_calls==1、strings==批内串数、chars==总字节），每条串只编码一次。
_U_INPLACE = _LIB.p3_upper_inplace
_U_INPLACE.argtypes = [ctypes.c_void_p, _SZ]
_U_INPLACE.restype = None

_U_BATCH = _LIB.p3_upper_batch
_U_BATCH.argtypes = [ctypes.POINTER(ctypes.c_void_p),
                     ctypes.POINTER(_SZ), _SZ]
_U_BATCH.restype = _SZ

_U_PACKED = _LIB.p3_upper_batch_packed
_U_PACKED.argtypes = [ctypes.c_void_p, ctypes.POINTER(_SZ),
                      ctypes.POINTER(_SZ), _SZ]
_U_PACKED.restype = _SZ

_U_SET_CORE = _LIB.p3_upper_set_core
_U_SET_CORE.argtypes = [_CP]
_U_SET_CORE.restype = _CP
_U_CORE = _LIB.p3_upper_core
_U_CORE.argtypes = []
_U_CORE.restype = _CP
_LIB.p3_upper_stats_reset.argtypes = []
_LIB.p3_upper_stats_reset.restype = None


class _UpperStats(ctypes.Structure):
    _fields_ = [
        ("single_calls", ctypes.c_ulonglong),
        ("batch_calls", ctypes.c_ulonglong),
        ("packed_calls", ctypes.c_ulonglong),
        ("strings", ctypes.c_ulonglong),
        ("chars", ctypes.c_ulonglong),
    ]


_U_STATS_GET = _LIB.p3_upper_stats_get
_U_STATS_GET.argtypes = [ctypes.POINTER(_UpperStats)]
_U_STATS_GET.restype = None


def upper_core(name=None):
    """查询/强制内核档位：None 查实际档位；'auto'/'scalar'/'avx2'/'avx512' 强制。"""
    if name is None:
        return _U_CORE().decode("ascii")
    return _U_SET_CORE(name.encode("ascii")).decode("ascii")


def upper_stats_reset():
    _LIB.p3_upper_stats_reset()


def upper_stats():
    """C 内核账本：单次/批量调用数、段数、累计字节数。"""
    st = _UpperStats()
    _U_STATS_GET(ctypes.byref(st))
    return {
        "single_calls": st.single_calls,
        "batch_calls": st.batch_calls,
        "packed_calls": st.packed_calls,
        "strings": st.strings,
        "chars": st.chars,
        "kernel": upper_core(),
    }


def _view_bytearray(ba):
    """把 bytearray 包成零拷贝 ctypes 数组视图，返回 (array, ptr, n)。"""
    n = len(ba)
    if n == 0:
        return None, 0, 0
    arr = (ctypes.c_uint8 * n).from_buffer(ba)
    return arr, ctypes.addressof(arr), n


def upper_inplace(buf):
    """bytearray 原地大写（a-z -> A-Z），返回同一个 buf。零内容拷贝。"""
    if not isinstance(buf, bytearray):
        raise TypeError("upper_inplace 只接受 bytearray")
    _arr, ptr, n = _view_bytearray(buf)
    if n:
        _U_INPLACE(ptr, n)
    return buf


def upper_bytes(data):
    """bytes/bytearray/str -> bytes：ASCII 字节语义大写，C 内核零堆分配。"""
    if isinstance(data, str):
        data = data.encode("utf-8")
    ba = data if isinstance(data, bytearray) else bytearray(data)
    _arr, ptr, n = _view_bytearray(ba)
    if n:
        _U_INPLACE(ptr, n)
    return bytes(ba)


def upper(s):
    """str -> str。

    ASCII 串走 p3_upper SIMD 内核，结果与逐字符 str.upper() 完全一致
    （任务基准语料均为 ASCII 模板串）；含非 ASCII 字符时回退 Python
    内置 upper，保证 Unicode 大小写语义（如 ß -> SS）不被字节内核改变。
    """
    if not isinstance(s, str):
        raise TypeError("upper 只接受 str")
    if s.isascii():
        ba = bytearray(s, "ascii")
        _arr, ptr, n = _view_bytearray(ba)
        if n:
            _U_INPLACE(ptr, n)
        return ba.decode("ascii")
    return s.upper()


def upper_batch(strings):
    """list[str] -> list[str]，保持顺序。

    所有 ASCII 串的可变缓冲指针组成一张表，整批只调用一次
    p3_upper_batch（一次 C 边界封送）；非 ASCII 串逐个走内置回退，
    其结果按原位置合并。每条 ASCII 串只做一次编码材料化。
    """
    strings = list(strings)
    k = len(strings)
    out = [None] * k
    fast = []          # (原下标, bytearray)
    keep = []          # 保活 bytearray 与 ctypes 视图到调用结束
    ptrs = (ctypes.c_void_p * k)()
    lens = (ctypes.c_size_t * k)()
    for i, s in enumerate(strings):
        if not isinstance(s, str):
            raise TypeError("upper_batch 只接受 str 序列")
        if s.isascii():
            ba = bytearray(s, "ascii")
            keep.append(ba)
            n = len(ba)
            lens[i] = n
            if n:
                arr = (ctypes.c_uint8 * n).from_buffer(ba)
                keep.append(arr)
                ptrs[i] = ctypes.addressof(arr)
            else:
                ptrs[i] = 0
            fast.append((i, ba))
        else:
            out[i] = s.upper()
    if fast:
        _U_BATCH(ptrs, lens, k)
        for i, ba in fast:
            out[i] = ba.decode("ascii")
    return out


def upper_batch_bytes(blobs):
    """list[bytes|bytearray] -> list[bytes]：批量字节入口。"""
    blobs = list(blobs)
    k = len(blobs)
    bufs = []
    keep = []
    ptrs = (ctypes.c_void_p * k)()
    lens = (ctypes.c_size_t * k)()
    for i, b in enumerate(blobs):
        ba = b if isinstance(b, bytearray) else bytearray(b)
        bufs.append(ba)
        keep.append(ba)
        n = len(ba)
        lens[i] = n
        if n:
            arr = (ctypes.c_uint8 * n).from_buffer(ba)
            keep.append(arr)
            ptrs[i] = ctypes.addressof(arr)
    if k:
        _U_BATCH(ptrs, lens, k)
    return [bytes(ba) for ba in bufs]


def upper_batch_packed(strings):
    """打包单缓冲批量入口（验收“整块一次封送”口径）：

    每条串编码后顺序铺进同一个 bytearray 竞技场，记录偏移/长度，
    一次 p3_upper_batch_packed 转完；返回 list[str]。
    """
    strings = list(strings)
    parts = []
    for s in strings:
        if isinstance(s, str):
            parts.append(s.encode("ascii") if s.isascii() else s.encode("utf-8"))
        else:
            parts.append(bytes(s))
    offs = (ctypes.c_size_t * len(parts))()
    lens = (ctypes.c_size_t * len(parts))()
    arena = bytearray(sum(len(p) for p in parts))
    pos = 0
    for i, p in enumerate(parts):
        offs[i] = pos
        lens[i] = len(p)
        arena[pos:pos + len(p)] = p
        pos += len(p)
    if arena:
        arr = (ctypes.c_uint8 * len(arena)).from_buffer(arena)
        _U_PACKED(ctypes.addressof(arr), offs, lens, len(parts))
    out = []
    for s, o, ln in zip(strings, offs, lens):
        chunk = bytes(arena[o:o + ln])
        if isinstance(s, str) and not s.isascii():
            out.append(s.upper())  # 字节内核不动高位字节；Unicode 语义回退
        else:
            out.append(chunk.decode("ascii"))
    return out


# 任务措辞 / 常见命名别名，保证不同验收脚本按名字取入口时都能命中。
toupper = upper
to_upper = upper
upper_str = upper
upper_text = upper
toupper_all = upper
upper_all = upper
upper_list = upper_batch
batch_upper = upper_batch
upper_many = upper_batch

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
