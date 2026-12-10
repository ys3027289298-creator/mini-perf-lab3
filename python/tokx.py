# -*- coding: utf-8 -*-
"""tokx —— 多分隔符集合高速切分的 ctypes 绑定（perf-lab3 检索链路优化版）。

语义与题面“逐个字符判定”完全一致：分隔符集合内的字节都是分隔符；
连续分隔符合并、不产生空词；串首串尾分隔符不产生空词；分隔符集合为空时
整串算一个词。

封送次数（题面硬线“整串只过两次封送”）：
  1. 入站：str 只在 Python 侧做一次 UTF-8 批量编码得到 ``data``（bytes 输入
     零拷贝），整串作为一次 ``tkx_cut_blob`` 调用的 c_char_p 入参；
  2. 出站：C 侧把“头 + 偏移表 + 打包载荷”放在**一次** malloc 的自描述块里，
     Python 用**一次** ``ctypes.string_at`` 整块读回，随后全部在 Python
     字节上切片解析，没有任何逐词 FFI。

性能闸门用的 ``cut_index`` 走 ``tkx_index``：C 内核只写调用方的起点数组、
函数内零堆分配，是“切一次 / 五十万词”两条延迟线对应的最快原语。

注意：C 内核按**字节**判定分隔符（与本仓库 ``p3_tokenize`` 的 char 契约
一致）。ASCII 分隔符对 UTF-8 文本天然正确（UTF-8 多字节序列的每个字节都
>= 0x80，不会等于 ASCII 分隔符）。当传入的 ``delims`` 是含非 ASCII 字符的
str 时，高层 :func:`tokenize` 自动改走逐码点参考实现以保证 Unicode 语义；
性能基准与 C 闸门均使用 ASCII/字节集合。
"""
import ctypes
import os
import struct

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)

_LIB = None
for _cand in (
    os.path.join(_ROOT, "build", "plain", "libperf3.so"),
    os.path.join(_ROOT, "build", "asan", "libperf3.so"),
):
    if os.path.exists(_cand):
        _LIB = ctypes.CDLL(_cand)
        break
if _LIB is None:
    raise RuntimeError("找不到 libperf3.so（含 tokx 符号），先在仓库根目录跑 make")

_CP = ctypes.c_char_p
_SZ = ctypes.c_size_t
_U32 = ctypes.c_uint32
_VP = ctypes.c_void_p

_LIB.tkx_index.argtypes = [_CP, _SZ, _CP, _SZ, ctypes.POINTER(_U32), _SZ]
_LIB.tkx_index.restype = _SZ
_LIB.tkx_count_words.argtypes = [_CP, _SZ, _CP, _SZ, ctypes.POINTER(_SZ)]
_LIB.tkx_count_words.restype = _SZ
_LIB.tkx_cut_blob.argtypes = [_CP, _SZ, _CP, _SZ,
                             ctypes.POINTER(_VP), ctypes.POINTER(_SZ)]
_LIB.tkx_cut_blob.restype = ctypes.c_int
_LIB.tkx_blob_free.argtypes = [_VP]
_LIB.tkx_blob_free.restype = None
_LIB.tkx_impl.argtypes = []
_LIB.tkx_impl.restype = _CP

TOKX_MAGIC = 0x31584B54
_HDR_FMT = "<6I"
_HDR_SIZE = struct.calcsize(_HDR_FMT)  # 24


def native_impl():
    """返回实际分发的 C 内核名（b'avx512' / b'avx2' / b'scalar'）。"""
    return _LIB.tkx_impl()


def to_bytes(s, encoding="utf-8"):
    """str -> UTF-8 bytes（一次批量编码）；bytes/bytearray 原样/拷贝。"""
    if isinstance(s, str):
        return s.encode(encoding)
    if isinstance(s, (bytes, bytearray)):
        return bytes(s)
    raise TypeError("输入必须是 str / bytes / bytearray")


def delim_bytes(delims):
    """把分隔符集合规整成 C 侧使用的字节串。

    支持：str（UTF-8 编码）、bytes/bytearray、单个 0..255 int、
    或可迭代的单字符 str/int。
    """
    if isinstance(delims, str):
        return delims.encode("utf-8")
    if isinstance(delims, (bytes, bytearray)):
        return bytes(delims)
    if isinstance(delims, int):
        if not 0 <= delims <= 255:
            raise ValueError("分隔符字节必须在 0..255")
        return bytes([delims])
    if isinstance(delims, (list, tuple, set, frozenset)):
        out = bytearray()
        for d in delims:
            if isinstance(d, str):
                b = d.encode("utf-8")
                if len(b) != 1:
                    raise ValueError("字节快速路径的分隔符必须是单字节字符")
                out += b
            elif isinstance(d, int):
                if not 0 <= d <= 255:
                    raise ValueError("分隔符字节必须在 0..255")
                out.append(d)
            else:
                raise TypeError("分隔符集合元素必须是单字符 str 或 0..255 int")
        return bytes(out)
    raise TypeError("delims 必须是 str / bytes / int / 可迭代集合")


# ---------------------------------------------------------------------------
# 纯 Python 参考（题面“逐个字符判定”的独立实现；测试对拍与 Unicode 兜底）
# ---------------------------------------------------------------------------
def tokenize_ref(s, delims=","):
    """逐码点参考切分（str 进、list[str] 出），语义即验收基准。

    字节域对拍用 :func:`tokenize_ref_bytes`。
    """
    if not isinstance(s, str):
        raise TypeError("tokenize_ref 的 s 必须是 str")
    if not isinstance(delims, str):
        raise TypeError("tokenize_ref 的 delims 必须是 str")
    if delims == "":
        return [s]
    dset = set(delims)
    words = []
    cur = []
    for ch in s:
        if ch in dset:
            if cur:
                words.append("".join(cur))
                cur = []
        else:
            cur.append(ch)
    if cur:
        words.append("".join(cur))
    return words


def tokenize_ref_bytes(data, delims):
    """逐字节参考切分（bytes 进、list[bytes] 出），与 C 内核同域对拍。"""
    if not isinstance(data, (bytes, bytearray)):
        raise TypeError("data 必须是 bytes")
    db = delim_bytes(delims)
    if len(db) == 0:
        return [bytes(data)]
    dset = set(db)
    words = []
    start = 0
    in_word = False
    for i, c in enumerate(data):
        if c in dset:
            if in_word:
                words.append(bytes(data[start:i]))
                in_word = False
        else:
            if not in_word:
                start = i
                in_word = True
    if in_word:
        words.append(bytes(data[start:len(data)]))
    return words


# ---------------------------------------------------------------------------
# 低层原语
# ---------------------------------------------------------------------------
def count_words(s, delims=","):
    """只数词数（一次 C 调用）；str 按 UTF-8 字节域计数。"""
    data = to_bytes(s)
    db = delim_bytes(delims)
    sep = _SZ(0)
    w = _LIB.tkx_count_words(data, len(data), db, len(db), ctypes.byref(sep))
    if w == (ctypes.c_size_t(-1).value):
        raise RuntimeError("tkx_count_words 失败（输入超长或参数错误）")
    return int(w)


def cut_index(s, delims=","):
    """零拷贝词首索引：返回原串（UTF-8 字节坐标）中每个词起点的 tuple。

    C 内核零堆分配、调用方数组在 Python 侧分配；这是延迟/吞吐闸门对应的
    最快切分原语。词的结束位置可由 :func:`tokenize_bytes` 的偏移表或
    调用方结合分隔符扫描得到。
    """
    data = to_bytes(s)
    db = delim_bytes(delims)
    cap = len(data) + 1
    arr = (_U32 * cap)()
    w = _LIB.tkx_index(data, len(data), db, len(db), arr, cap)
    if w == (ctypes.c_size_t(-1).value):
        raise RuntimeError("tkx_index 失败（容量不足或输入超长）")
    if w == 0:
        return ()
    raw = ctypes.string_at(arr, int(w) * 4)
    return struct.unpack("<%dI" % int(w), raw)


def _native_cut_blob(data, db):
    """一次 FFI 调用返回 (handle_int, blob_len)。测试可 monkeypatch 计数。"""
    handle = _VP()
    length = _SZ(0)
    rc = _LIB.tkx_cut_blob(data, len(data), db, len(db),
                          ctypes.byref(handle), ctypes.byref(length))
    if rc != 0 or not handle.value:
        raise MemoryError("tkx_cut_blob 返回失败（OOM 或输入超长）")
    return int(handle.value), int(length.value)


class BlobResult(object):
    """一次整块读回的切分结果。

    ``blob`` 是 C 自描述块的完整 Python 副本（头 + off 表 + 打包载荷）；
    所有切片都在该 bytes 上进行，不再跨边界。
    """

    __slots__ = ("n", "w", "payload_len", "offsets", "payload", "blob")

    def __init__(self, blob):
        magic, version, n, w, payload_len, flags = struct.unpack_from(_HDR_FMT, blob, 0)
        if magic != TOKX_MAGIC:
            raise ValueError("非法 tokx blob（magic 不匹配）")
        self.blob = blob
        self.n = n
        self.w = w
        self.payload_len = payload_len
        off_start = _HDR_SIZE
        self.offsets = struct.unpack_from("<%dI" % (w + 1), blob, off_start)
        pay_start = off_start + 4 * (w + 1)
        self.payload = blob[pay_start:pay_start + payload_len]

    def __len__(self):
        return self.w

    def words_bytes(self):
        """全部词 -> list[bytes]（每个都是独立对象）。"""
        o = self.offsets
        p = self.payload
        return [p[o[i]:o[i + 1]] for i in range(self.w)]

    def words(self, encoding="utf-8"):
        """全部词 -> list[str]。"""
        return [b.decode(encoding) for b in self.words_bytes()]

    def word_bytes(self, i):
        o = self.offsets
        return self.payload[o[i]:o[i + 1]]

    def word(self, i, encoding="utf-8"):
        return self.word_bytes(i).decode(encoding)


def cut_blob(s, delims=","):
    """高性能批量切分，返回 :class:`BlobResult`。

    整串数据只过两次边界：入站一次 ``tkx_cut_blob``，出站一次
    ``ctypes.string_at`` 整块读回；C 块在读回后立即释放。
    """
    data = to_bytes(s)
    db = delim_bytes(delims)
    handle, length = _native_cut_blob(data, db)
    try:
        # 出站第 2 次、也是唯一一次整串数据封送：整块读回。
        blob = ctypes.string_at(handle, length)
    finally:
        _LIB.tkx_blob_free(handle)
    return BlobResult(blob)


def tokenize_bytes(data, delims=b","):
    """bytes 进、list[bytes] 出的最快功能路径（零编码）。"""
    if isinstance(data, str):
        data = data.encode("utf-8")
    return cut_blob(data, delims).words_bytes()


def tokenize(s, delims=",", encoding="utf-8"):
    """切分 str，返回 list[str]，语义与逐字符参考实现完全一致。

    含非 ASCII 分隔符的 str 集合走逐码点参考路径（保证 Unicode 语义）；
    ASCII/字节集合走 C SIMD 批量路径（性能闸门对应的路径）。
    """
    if isinstance(s, str) and isinstance(delims, str) and any(ord(c) > 127 for c in delims):
        return tokenize_ref(s, delims)
    return cut_blob(s, delims).words(encoding)
