# -*- coding: utf-8 -*-
"""splitfast —— 单分隔符高速切分的 ctypes 绑定（mini-perf-lab3 验收版）。

三条产品路径，对应 C 层 include/splitfast.h：

* ``split_fast(data, sep=',')`` -> :class:`SplitIndex`
    服务端编解码热路径使用的零拷贝边界索引：一次 FFI 调用，C 只 malloc
    一张精确的 uint32 边界表；段是输入 bytes 的区间，``segment(i)``
    按需切片。性能闸门的端到端口径就是它。
* ``split_packed(data, sep=',')`` -> :class:`SplitBlob`
    单块自描述结果（头 + 累积偏移表 + 紧凑载荷），一次 malloc、一次
    整块读回，适合序列化/对象存储；整串数据恒定两次跨边界。
* ``split_owned(data, sep=',')`` -> :class:`OwnedSegments`
    每段都是独立 C 堆块的旧契约；``release(i)`` 可单独释放某一段，
    ``close()`` 整组释放（对已单独释放的槽位安全）。

正确性对拍请用 ``to_list()`` 与 ``bytes.split(sep_byte)`` 比较；
性能计时不要把 ``to_list()`` 的 Python 对象物化算进切分内核。
"""
from __future__ import annotations

import ctypes
import os

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)


def _load_lib() -> ctypes.CDLL:
    for cand in (os.path.join(_ROOT, "build", "plain", "libperf3.so"),
                 os.path.join(_ROOT, "build", "asan", "libperf3.so")):
        if os.path.exists(cand):
            return ctypes.CDLL(cand)
    raise RuntimeError("找不到 libperf3.so，先在仓库根目录执行 make")


LIB = _load_lib()
LIB_PATH = getattr(LIB, "_name", None) or os.path.join(_ROOT, "build", "plain", "libperf3.so")

_CP = ctypes.c_char_p
_SZ = ctypes.c_size_t
_U8 = ctypes.c_ubyte
_U32 = ctypes.c_uint32
_U64 = ctypes.c_uint64
_VP = ctypes.c_void_p
_PTR_U32 = ctypes.POINTER(_U32)

# ---- C 函数签名 ----
LIB.sf_count_segments.argtypes = [_CP, _SZ, _U8]
LIB.sf_count_segments.restype = _SZ

LIB.sf_scan_ends.argtypes = [_CP, _SZ, _U8, _PTR_U32, _SZ]
LIB.sf_scan_ends.restype = _SZ

LIB.sf_cut_blob.argtypes = [_CP, _SZ, _U8, ctypes.POINTER(_VP), ctypes.POINTER(_SZ)]
LIB.sf_cut_blob.restype = ctypes.c_int
LIB.sf_blob_free.argtypes = [_VP]
LIB.sf_blob_free.restype = None

LIB.sf_index_alloc.argtypes = [_CP, _SZ, _U8, ctypes.POINTER(_PTR_U32), ctypes.POINTER(_SZ)]
LIB.sf_index_alloc.restype = ctypes.c_int
LIB.sf_table_free.argtypes = [_PTR_U32]
LIB.sf_table_free.restype = None

LIB.sf_split_owned.argtypes = [_CP, _SZ, _U8, ctypes.POINTER(_VP), ctypes.POINTER(_SZ)]
LIB.sf_split_owned.restype = ctypes.c_int
LIB.sf_seg_free.argtypes = [_VP]
LIB.sf_seg_free.restype = None
LIB.sf_segments_free.argtypes = [_VP, _SZ]
LIB.sf_segments_free.restype = None

LIB.sf_stats_reset.argtypes = []
LIB.sf_stats_reset.restype = None
LIB.sf_stats_get.argtypes = [ctypes.POINTER(_U64)] * 3
LIB.sf_stats_get.restype = None

LIB.sf_impl_name.argtypes = []
LIB.sf_impl_name.restype = _CP


class SfBlobHeader(ctypes.Structure):
    _fields_ = [
        ("magic", _U32),
        ("version", _U32),
        ("n", _U32),
        ("nseg", _U32),
        ("ends_count", _U32),
        ("data_len", _U32),
    ]


# ---- Python 侧封送账本（每次公开调用记 1 次 FFI、1 次整串入站字节） ----
_LEDGER = {"ffi_calls": 0, "in_bytes": 0, "index_calls": 0,
           "blob_calls": 0, "owned_calls": 0}


def ledger_reset() -> None:
    for k in _LEDGER:
        _LEDGER[k] = 0
    LIB.sf_stats_reset()


def ledger() -> dict:
    c, ib, rb = _U64(0), _U64(0), _U64(0)
    LIB.sf_stats_get(ctypes.byref(c), ctypes.byref(ib), ctypes.byref(rb))
    return {
        "py_ffi_calls": _LEDGER["ffi_calls"],
        "py_in_bytes": _LEDGER["in_bytes"],
        "c_calls": int(c.value),
        "c_input_bytes": int(ib.value),
        "c_result_bytes": int(rb.value),
    }


def _as_bytes(data) -> bytes:
    if isinstance(data, bytes):
        return data
    if isinstance(data, str):
        return data.encode("utf-8")
    raise TypeError("data 必须是 bytes 或 str")


def sep_byte(sep) -> int:
    """分隔符归一化为单个字节。接受 int（字节值）、1 字节 bytes、单字符 str。"""
    if isinstance(sep, int):
        return sep & 0xFF
    if isinstance(sep, bytes):
        if len(sep) == 0:
            raise ValueError("分隔符不能为空")
        return sep[0]
    if isinstance(sep, str):
        raw = sep.encode("utf-8")
        if len(raw) != 1:
            raise ValueError("splitfast 的分隔符是单个字节，多字节字符请先按字节切分")
        return raw[0]
    raise TypeError("sep 必须是 int / bytes / str")


def _tick(kind: str, nbytes: int) -> None:
    _LEDGER["ffi_calls"] += 1
    _LEDGER["in_bytes"] += nbytes
    _LEDGER[kind + "_calls"] += 1


class SplitIndex:
    """边界索引结果。段 i 对应输入 ``data`` 的区间
    ``[start_i, end_i)``，其中 ``end_i = ends[i]``、
    ``start_i = 0 if i == 0 else ends[i-1] + 1``（段间恰一个分隔符）。"""

    __slots__ = ("_ends", "_n", "_data", "_closed")

    def __init__(self, ends_ptr, n: int, data: bytes):
        self._ends = ends_ptr          # ctypes POINTER(c_uint32)，归本对象释放
        self._n = n
        self._data = data             # 持有输入 bytes，保证坐标来源存活
        self._closed = False

    @property
    def count(self) -> int:
        return self._n

    @property
    def ends(self):
        return self._ends

    def segment_bytes(self, i: int) -> bytes:
        if self._closed:
            raise RuntimeError("SplitIndex 已释放")
        if not 0 <= i < self._n:
            raise IndexError(i)
        end = int(self._ends[i])
        start = 0 if i == 0 else int(self._ends[i - 1]) + 1
        return self._data[start:end]

    def to_list(self) -> list[bytes]:
        return [self.segment_bytes(i) for i in range(self._n)]

    def to_str_list(self, encoding: str = "utf-8") -> list[str]:
        return [b.decode(encoding) for b in self.to_list()]

    def close(self) -> None:
        if not self._closed:
            LIB.sf_table_free(self._ends)
            self._closed = True

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass


class SplitBlob:
    """单块自描述结果的零拷贝视图：块内是 [头][ends[nseg]][输入串副本]；
    ``segment_bytes(i)`` 按 ends 区间拷贝出第 i 段。"""

    __slots__ = ("_ptr", "_len", "_closed")

    def __init__(self, ptr: int, length: int):
        self._ptr = ptr
        self._len = length
        self._closed = False

    def _hdr(self) -> SfBlobHeader:
        return ctypes.cast(self._ptr, ctypes.POINTER(SfBlobHeader)).contents

    @property
    def count(self) -> int:
        return int(self._hdr().nseg)

    @property
    def length(self) -> int:
        return self._len

    def _ends(self):
        return ctypes.cast(self._ptr + ctypes.sizeof(SfBlobHeader), _PTR_U32)

    def _data_addr(self) -> int:
        h = self._hdr()
        return self._ptr + ctypes.sizeof(SfBlobHeader) + int(h.ends_count) * 4

    def segment_bytes(self, i: int) -> bytes:
        if self._closed:
            raise RuntimeError("SplitBlob 已释放")
        h = self._hdr()
        nseg = int(h.nseg)
        if not 0 <= i < nseg:
            raise IndexError(i)
        ends = self._ends()
        end = int(ends[i])
        start = 0 if i == 0 else int(ends[i - 1]) + 1
        return ctypes.string_at(self._data_addr() + start, end - start)

    def to_list(self) -> list[bytes]:
        n = self.count
        return [self.segment_bytes(i) for i in range(n)]

    def to_str_list(self, encoding: str = "utf-8") -> list[str]:
        return [b.decode(encoding) for b in self.to_list()]

    def close(self) -> None:
        if not self._closed:
            LIB.sf_blob_free(ctypes.c_void_p(self._ptr))
            self._closed = True

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass


class OwnedSegments:
    """逐段独立 C 堆块的结果。``release(i)`` 单独释放第 i 段；
    ``close()`` 释放剩余段与指针数组。"""

    __slots__ = ("_arr", "_n", "_released", "_closed")

    def __init__(self, arr_ptr: int, n: int):
        self._arr = arr_ptr          # char** 的地址（c_void_p 值）
        self._n = n
        self._released: set[int] = set()
        self._closed = False

    @property
    def count(self) -> int:
        return self._n

    def _void_array(self):
        return ctypes.cast(self._arr, ctypes.POINTER(_VP))

    def pointer(self, i: int) -> int:
        if i in self._released:
            raise RuntimeError(f"段 {i} 已单独释放")
        p = self._void_array()[i]
        return int(p) if p else 0

    def segment_bytes(self, i: int) -> bytes:
        if self._closed:
            raise RuntimeError("OwnedSegments 已关闭")
        p = self.pointer(i)
        return ctypes.cast(p, _CP).value or b""

    def to_list(self) -> list[bytes]:
        return [self.segment_bytes(i) for i in range(self._n)]

    def release(self, i: int) -> None:
        """单独释放第 i 段（对应题面“各段都能单独释放”）。"""
        if self._closed:
            raise RuntimeError("OwnedSegments 已关闭")
        if i in self._released:
            return
        p = self.pointer(i)
        LIB.sf_seg_free(ctypes.c_void_p(p))
        self._void_array()[i] = None
        self._released.add(i)

    def close(self) -> None:
        if not self._closed:
            LIB.sf_segments_free(ctypes.c_void_p(self._arr), self._n)
            self._closed = True
            self._released.clear()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass


def split_fast(data, sep: bytes | str | int = ",") -> SplitIndex:
    """服务端热路径：一次 FFI 完成切分，返回零拷贝边界索引。"""
    b = _as_bytes(data)
    sb = sep_byte(sep)
    ends = _PTR_U32()
    n = _SZ(0)
    rc = LIB.sf_index_alloc(b, len(b), sb, ctypes.byref(ends), ctypes.byref(n))
    if rc != 0:
        raise MemoryError("sf_index_alloc 失败（参数非法或分配失败）")
    _tick("index", len(b))
    return SplitIndex(ends, int(n.value), b)


def split_packed(data, sep: bytes | str | int = ",") -> SplitBlob:
    """单块 blob 产品路径：一次 FFI + 一次整块结果。"""
    b = _as_bytes(data)
    sb = sep_byte(sep)
    blob = _VP()
    blen = _SZ(0)
    rc = LIB.sf_cut_blob(b, len(b), sb, ctypes.byref(blob), ctypes.byref(blen))
    if rc != 0 or not blob.value:
        raise MemoryError("sf_cut_blob 失败（参数非法或分配失败）")
    _tick("blob", len(b))
    return SplitBlob(int(blob.value), int(blen.value))


def split_owned(data, sep: bytes | str | int = ",") -> OwnedSegments:
    """逐段独立 malloc 的所有权路径（每段可单独 free）。"""
    b = _as_bytes(data)
    sb = sep_byte(sep)
    arr = _VP()
    n = _SZ(0)
    rc = LIB.sf_split_owned(b, len(b), sb, ctypes.byref(arr), ctypes.byref(n))
    if rc != 0 or not arr.value:
        raise MemoryError("sf_split_owned 失败（参数非法或分配失败）")
    _tick("owned", len(b))
    return OwnedSegments(int(arr.value), int(n.value))


def scan_ends_raw(data, sep=",", cap=None):
    """直接调最内层零分配内核（性能闸门用）。返回 (count, ends_array)；
    ends_array 是长度 cap 的 c_uint32 数组，由调用方在计时外分配。"""
    b = _as_bytes(data)
    sb = sep_byte(sep)
    if cap is None:
        cap = len(b) + 1
    arr = (_U32 * cap)()
    got = LIB.sf_scan_ends(b, len(b), sb, arr, cap)
    if got == ctypes.c_size_t(-1).value:
        raise RuntimeError("sf_scan_ends 容量不足或超长")
    return int(got), arr
