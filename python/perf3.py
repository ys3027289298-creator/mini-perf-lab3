# -*- coding: utf-8 -*-
"""ctypes 绑定。"""
import ctypes
import os
import struct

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


# ================= 限段切分（报文路径的高性能批量路径） =================
#
# 旧 split 的成本结构：整串 encode 一次进 C；C 里每段 malloc 一块并 memcpy；
# Python 侧再对每个段做一次 ctypes 取值 + decode —— 段数 N 就有 N 次逐段
# 封送，四段的小串也要 ~2.5us（单次墙钟约 5us）。
#
# 新路径 p3_split_limited_ends 一趟扫描只产出“结束偏移表”，内核零堆分配、
# 零逐段封送：整串 bytes 以指针形式入一次边界（str 只在 Python 侧批量
# encode 一次），偏移表由调用方的 ctypes 数组承载，段在 Python 内按偏移
# 切片。无论段数多少，整串数据恒定只过一次 FFI（索引设计不需要把串拷回）。
_U32 = ctypes.c_uint32
_U32_MAX = 0xFFFFFFFF

# 热函数刻意不设 argtypes：Python 3.12 的 argtypes 逐参转换会让一次 ctypes
# 调用从 ~130ns 涨到 ~300ns。这里所有实参都由本模块构造、类型固定：
# bytes -> c_char_p（默认转换即传缓冲指针，零拷贝）；int -> 整型寄存器
# （长度/容量均受实际缓冲约束且拒绝 >uint32）；ctypes 数组实例 -> 数组指针。
_p3_split_limited_ends = _LIB.p3_split_limited_ends
_p3_split_limited_ends.restype = _SZ


def sep_byte(sep):
    """把单字符/单字节分隔符规整成 C 的 unsigned char 字节值。"""
    if isinstance(sep, str):
        b = sep.encode("utf-8")
        if len(b) != 1:
            raise ValueError("快速路径只支持单字符分隔符: %r" % (sep,))
        return b[0]
    if isinstance(sep, (bytes, bytearray)):
        if len(sep) != 1:
            raise ValueError("快速路径只支持单字节分隔符: %r" % (sep,))
        return sep[0]
    if isinstance(sep, int):
        if not 0 <= sep <= 255:
            raise ValueError("分隔符字节必须在 0..255: %r" % (sep,))
        return sep
    raise TypeError("sep 必须是单字符 str / 单字节 bytes / 0..255 int")


def to_bytes(s, encoding="utf-8"):
    """str 批量编码成 UTF-8 bytes（一次）；bytes/bytearray 原样拷贝成 bytes。"""
    if isinstance(s, str):
        return s.encode(encoding)
    if isinstance(s, (bytes, bytearray)):
        return bytes(s)
    raise TypeError("输入必须是 str 或 bytes，得到 %r" % type(s))


def split_table(max_segments):
    """分配接收偏移表的 ctypes 数组（max_segments 个 uint32）。"""
    m = int(max_segments)
    if m < 1:
        raise ValueError("max_segments 必须 >= 1")
    return (_U32 * m)()


def split_ends(data, sep_b, max_segments, table):
    """边界内核：一次 FFI 调用完成限段扫描并写偏移表。

    约定（由上层保证，热路径不做逐参检查）：
      data         : bytes，原始报文（C 侧只读，调用期间保持存活）；
      sep_b        : int，分隔符字节 0..255；
      max_segments : int，段数上限 M（>=1）；
      table        : (c_uint32 * cap) 数组且 cap >= M。
    返回实际段数 k；table[0:k] 是每段在 data 中的排他结束偏移。
    """
    return _p3_split_limited_ends(data, len(data), sep_b, max_segments,
                                  table, max_segments)


class SplitIndex(object):
    """一次限段切分的边界索引 + 原串引用。

    构造只触发一次 C 扫描；之后 :meth:`segment_bytes` / :meth:`to_list`
    全部在已持有的 bytes 上切片，不再跨 FFI 边界。偏移表可由调用方传入
    复用（热路径基准 / 服务端 scratch），否则按上限一次性分配。
    """

    __slots__ = ("data", "ends", "n", "max_segments")

    def __init__(self, data, sep=",", max_segments=None, table=None,
                 encoding="utf-8", _data_ready=False):
        if not _data_ready:
            data = to_bytes(data, encoding)
        if not isinstance(data, bytes):
            raise TypeError("SplitIndex 需要 bytes")
        if len(data) > _U32_MAX:
            raise ValueError("串长超过 uint32 边界表容量")
        sep_b = sep_byte(sep)
        if max_segments is None:
            # 不限段：先数分隔符，按自然段数精确分配表（避免 4n 的大表）。
            max_segments = data.count(bytes((sep_b,))) + 1
        m = int(max_segments)
        if m < 1:
            raise ValueError("max_segments 必须 >= 1")
        if table is None:
            table = split_table(m)
        self.data = data
        self.ends = table
        self.max_segments = m
        self.n = int(split_ends(data, sep_b, m, table))

    def __len__(self):
        return self.n

    def __getitem__(self, i):
        return self.segment(i)

    def span(self, i):
        """第 i 段的 (起点, 排他结束)，坐标在原始 bytes 内。"""
        if i < 0:
            i += self.n
        if not 0 <= i < self.n:
            raise IndexError("段索引越界: %d (n=%d)" % (i, self.n))
        start = 0 if i == 0 else int(self.ends[i - 1]) + 1
        return start, int(self.ends[i])

    def offsets(self):
        """返回 k 个段结束偏移（Python int 列表）。"""
        return [int(self.ends[i]) for i in range(self.n)]

    def _offset_tuple(self):
        # 一次性把表里前 n 个 uint32 批量解成普通 int 元组，
        # 避免在 20 万段的切片循环里逐次付 ctypes 索引转换。
        return struct.unpack_from("<%dI" % self.n, self.ends, 0)

    def segment_bytes(self, i):
        a, b = self.span(i)
        return self.data[a:b]

    def segment(self, i, encoding="utf-8"):
        return self.segment_bytes(i).decode(encoding)

    def to_bytes_list(self):
        """全部段 -> list[bytes]，语义等价于 data.split(sep_byte)（保留空段）。"""
        offs = self._offset_tuple()
        d = self.data
        n = self.n
        out = [d[:offs[0]]]
        append = out.append
        for i in range(1, n):
            append(d[offs[i - 1] + 1:offs[i]])
        return out

    def to_list(self, encoding="utf-8"):
        """全部段 -> list[str]，与 ``s.split(sep, max_segments-1)`` 完全一致。"""
        offs = self._offset_tuple()
        d = self.data
        n = self.n
        out = [d[:offs[0]].decode(encoding)]
        append = out.append
        for i in range(1, n):
            append(d[offs[i - 1] + 1:offs[i]].decode(encoding))
        return out


def split_index(s, sep=",", max_segments=None, encoding="utf-8"):
    """切分并返回 :class:`SplitIndex`（只过一次 FFI，段可惰性取）。"""
    return SplitIndex(s, sep, max_segments=max_segments, encoding=encoding)


def split_limited(s, sep=",", max_segments=None, encoding="utf-8"):
    """限段切分，返回 list[str]。

    - ``max_segments=M``：最多 M 段；自然段数更多时最后一段收下剩余全部
      （含剩余分隔符），等价于 ``s.split(sep, M - 1)``；
    - ``max_segments=None``：不限段，等价于 ``s.split(sep)``，保留空段。
    """
    return split_index(s, sep, max_segments=max_segments,
                       encoding=encoding).to_list(encoding)


def split_limited_bytes(s, sep=b",", max_segments=None):
    """bytes/str 进、list[bytes] 出的路径（服务端报文多为 bytes 时用）。"""
    return SplitIndex(s, sep, max_segments=max_segments).to_bytes_list()


def split_n(s, sep=",", max_segments=4, encoding="utf-8"):
    """仓库 C ``p3_split_n`` 的高性能 Python 对应物：段数上限 + 尾段收底。"""
    if max_segments is None:
        raise ValueError("split_n 需要显式 max_segments")
    return split_limited(s, sep, int(max_segments), encoding)


# 命名别名：题面称“限段切分”，C 符号为 p3_split_limited_ends。
split_limit = split_limited
limited_split = split_limited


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
