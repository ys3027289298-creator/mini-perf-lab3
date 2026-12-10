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


# ---- 第三批：二进制 PackBits 风格 RLE（字节安全） ----
_BIN_P = ctypes.POINTER(ctypes.c_ubyte)
_BIN_PP = ctypes.POINTER(ctypes.c_char_p)
_SIZE_T_P = ctypes.POINTER(ctypes.c_size_t)
_FAIL = ctypes.c_size_t(-1).value
# 模块级别名，便于基准里统计真正跨封送的调用次数
_BATCH_ENC = _LIB.p3_rle_encode_bin_batch
_BATCH_DEC = _LIB.p3_rle_decode_bin_batch

_LIB.p3_rle_bin_maxlen.argtypes = [_SZ]
_LIB.p3_rle_bin_maxlen.restype = _SZ
_LIB.p3_rle_encode_bin.argtypes = [_BIN_P, _SZ, _BIN_P, _SZ]
_LIB.p3_rle_encode_bin.restype = _SZ
_LIB.p3_rle_decode_bin.argtypes = [_BIN_P, _SZ, _BIN_P, _SZ]
_LIB.p3_rle_decode_bin.restype = _SZ
_LIB.p3_rle_bin_decoded_len.argtypes = [_BIN_P, _SZ]
_LIB.p3_rle_bin_decoded_len.restype = _SZ
_BATCH_ENC.argtypes = [_BIN_PP, _SIZE_T_P, _SZ, _BIN_P, _SZ, _SIZE_T_P]
_BATCH_ENC.restype = _SZ
_BATCH_DEC.argtypes = [_BIN_PP, _SIZE_T_P, _SZ, _BIN_P, _SZ, _SIZE_T_P]
_BATCH_DEC.restype = _SZ


def _as_ubyte(data):
    n = len(data)
    # bytearray 直接初始化，避免对大数据做 *data 解包
    buf = (ctypes.c_ubyte * (n or 1)).from_buffer_copy(bytearray(data or b"\0"))
    return buf, n


def _maxlen(n):
    # 与 C 侧 p3_rle_bin_maxlen 同公式，省一次跨封送调用
    if n == 0:
        return 0
    return n + (n + 2) // 3


class _BufferCache:
    """按容量复用 ctypes 缓冲，避免热路径上每次重分配。

    非线程安全：服务端每条连接/每个工作线程持有自己的绑定模块状态时使用；
    多线程共享需在外层加锁或改用每线程缓存。
    """

    def __init__(self):
        self._items = {}

    def get(self, size):
        key = size
        buf = self._items.get(key)
        if buf is None:
            buf = (ctypes.c_ubyte * max(size, 1))()
            self._items[key] = buf
        return buf


_in_cache = _BufferCache()
_out_cache = _BufferCache()


def rle_bin(data, _reuse=False):
    """压一条 bytes，返回压后的 bytes。

    _reuse=True 时输入/输出缓冲走线程内缓存复用（热路径用），
    返回值仍是独立 bytes，缓冲内容会被下一次调用覆盖。
    """
    n = len(data)
    cap = _maxlen(n)
    if _reuse:
        inp = _in_cache.get(n)
        ctypes.memmove(inp, bytes(data), n)
        out = _out_cache.get(cap)
    else:
        inp, _ = _as_ubyte(data)
        out = (ctypes.c_ubyte * (cap or 1))()
    m = _LIB.p3_rle_encode_bin(inp, n, out, cap)
    if m == _FAIL:
        raise RuntimeError("rle_bin encode failed")
    return ctypes.string_at(out, m)


def rle_bin_view(buf):
    """零拷贝压一条：buf 必须是可写缓冲（bytearray）。

    服务端从 socket/缓冲池拿到的就是 bytearray，C 直接读调用方内存，
    不做输入复制；输出缓冲按容量复用。返回独立 bytes。
    """
    if not isinstance(buf, bytearray):
        raise TypeError("rle_bin_view expects a writable bytearray")
    n = len(buf)
    if n == 0:
        return b""
    cap = _maxlen(n)
    inp = (ctypes.c_ubyte * (n or 1)).from_buffer(buf)
    out = _out_cache.get(cap)
    m = _LIB.p3_rle_encode_bin(inp, n, out, cap)
    if m == _FAIL:
        raise RuntimeError("rle_bin_view encode failed")
    return ctypes.string_at(out, m)


def rle_bin_decode(data, orig_len=None):
    """解一条。orig_len 给定时省一次长度查询封送。"""
    inp, n = _as_ubyte(data)
    if orig_len is None:
        orig_len = _LIB.p3_rle_bin_decoded_len(inp, n)
        if orig_len == _FAIL:
            raise RuntimeError("rle_bin_decode: malformed input")
    out = _out_cache.get(orig_len or 1)
    m = _LIB.p3_rle_decode_bin(inp, n, out, orig_len)
    if m == _FAIL:
        raise RuntimeError("rle_bin_decode failed")
    return ctypes.string_at(out, m)


def rle_bin_batch(items):
    """整批一次封送压完，返回每条压后的 bytes 列表。"""
    count = len(items)
    arr = (ctypes.c_char_p * (count or 1))()
    lens = (ctypes.c_size_t * (count or 1))()
    total = 0
    for i, it in enumerate(items):
        if not isinstance(it, (bytes, bytearray)):
            raise TypeError("batch items must be bytes")
        arr[i] = bytes(it)
        lens[i] = len(it)
        total += len(it)
    cap = sum(_maxlen(len(it)) for it in items)
    out = _out_cache.get(cap)
    out_lens = (ctypes.c_size_t * (count or 1))()
    m = _BATCH_ENC(arr, lens, count, out, cap, out_lens)
    if m == _FAIL:
        raise RuntimeError("rle_bin_batch encode failed")
    result, off = [], 0
    for i in range(count):
        ln = out_lens[i]
        result.append(ctypes.string_at(ctypes.addressof(out) + off, ln))
        off += ln
    return result


def rle_bin_decode_batch(items, orig_sizes=None):
    """整批一次封送解完；orig_sizes 给定时全程只有编/解各一次封送。"""
    count = len(items)
    arr = (ctypes.c_char_p * (count or 1))()
    lens = (ctypes.c_size_t * (count or 1))()
    total = 0
    for i, it in enumerate(items):
        arr[i] = bytes(it)
        lens[i] = len(it)
        if orig_sizes is not None:
            total += orig_sizes[i]
        else:
            inp, ilen = _as_ubyte(it)
            dl = _LIB.p3_rle_bin_decoded_len(inp, ilen)
            if dl == _FAIL:
                raise RuntimeError("rle_bin_decode_batch: malformed input")
            total += dl
    out = (ctypes.c_ubyte * (total or 1))()
    out_lens = (ctypes.c_size_t * (count or 1))()
    m = _BATCH_DEC(arr, lens, count, out, total, out_lens)
    if m == _FAIL:
        raise RuntimeError("rle_bin_decode_batch failed")
    result, off = [], 0
    for i in range(count):
        ln = out_lens[i]
        result.append(ctypes.string_at(ctypes.addressof(out) + off, ln))
        off += ln
    return result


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
