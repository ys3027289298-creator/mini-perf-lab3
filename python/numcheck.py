# -*- coding: utf-8 -*-
"""numcheck 快核的 ctypes 绑定。

库由 Makefile 构建为 build/plain/libperf3.so（同时包含原 perf3 六十余个
慢实现与本轮 numcheck 快核；numcheck 公共入口在 AVX2 机器上自动分发到
src/numcheck_avx2.c 的单遍 SIMD 内核，无 AVX2 时回退标量）。

性能关键：判一百万条不要逐条过 ctypes（单次封送 ~200ns），而是把整份
上报文本一次性传给 classify_lines / classify_lines_ex，一次调用完成
分行 + 判定 + 统计。
"""
import ctypes
import os

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)

_LIB_PATH = os.environ.get("NUMCHECK_LIB")
if _LIB_PATH is None:
    for cand in (os.path.join(_ROOT, "build", "plain", "libperf3.so"),
                 os.path.join(_ROOT, "build", "asan", "libperf3.so")):
        if os.path.exists(cand):
            _LIB_PATH = cand
            break
if _LIB_PATH is None:
    raise RuntimeError("找不到 libperf3.so，先在仓库根目录执行 make")

_LIB = ctypes.CDLL(_LIB_PATH)

CP = ctypes.c_char_p
SZ = ctypes.c_size_t
U8P = ctypes.POINTER(ctypes.c_uint8)


class NCStats(ctypes.Structure):
    """与 include/numcheck.h 的 nc_stats_t 字段顺序/宽度严格一致。"""
    _fields_ = [
        ("records", SZ),
        ("valid", SZ),
        ("invalid", SZ),
        ("empty", SZ),
        ("signed_cnt", SZ),
        ("dot_cnt", SZ),
        ("shape", SZ * 5),
        ("reason", SZ * 7),
        ("letter_records", SZ),
        ("max_len", SZ),
        ("total_bytes", SZ),
    ]


_LIB.nc_is_number.argtypes = [CP]
_LIB.nc_is_number.restype = ctypes.c_int
_LIB.nc_is_number_n.argtypes = [CP, SZ]
_LIB.nc_is_number_n.restype = ctypes.c_int
_LIB.nc_scan_record.argtypes = [CP, SZ, U8P]
_LIB.nc_scan_record.restype = ctypes.c_int
_LIB.nc_classify_lines.argtypes = [CP, SZ, U8P, SZ, ctypes.POINTER(NCStats)]
_LIB.nc_classify_lines.restype = SZ
_LIB.nc_classify_lines_ex.argtypes = [CP, SZ, U8P, U8P, SZ,
                                      ctypes.POINTER(NCStats)]
_LIB.nc_classify_lines_ex.restype = SZ
_LIB.nc_stats_init.argtypes = [ctypes.POINTER(NCStats)]
_LIB.nc_stats_init.restype = None
_LIB.p3_is_number.argtypes = [CP]
_LIB.p3_is_number.restype = ctypes.c_int
_LIB.p3_hash_fnv.argtypes = [CP]
_LIB.p3_hash_fnv.restype = ctypes.c_uint


def _as_bytes(s):
    if isinstance(s, bytes):
        return s
    if isinstance(s, str):
        return s.encode("utf-8")
    raise TypeError("只接受 str/bytes，得到 %r" % type(s))


def is_number(s):
    """单条判定（NUL 结尾便捷入口，走公共分发）。"""
    return bool(_LIB.nc_is_number(_as_bytes(s)))


def is_number_n(buf, n):
    """显式长度判定；buf 为 bytes（可含 NUL，按 n 扫描）。"""
    return bool(_LIB.nc_is_number_n(buf, n))


def p3_is_number(s):
    """仓库旧判定（对照/差分预言机）。"""
    return bool(_LIB.p3_is_number(_as_bytes(s)))


def classify_lines(buf, cap=None, with_stats=True):
    """整份上报文本 -> 逐条 0/1。

    返回 (verdicts, stats)；verdicts 是 c_uint8 数组（长度 >= 记录数），
    stats 是 NCStats 或 None。计时场景可传 with_stats=False 省掉统计结构。
    """
    data = _as_bytes(buf)
    if cap is None:
        # 行数上界：每条记录至少占一个字节（含空行的换行），len 足够
        cap = max(1, len(data))
    verdicts = (ctypes.c_uint8 * cap)()
    st = NCStats() if with_stats else None
    n = _LIB.nc_classify_lines(data, len(data), verdicts, cap,
                              ctypes.byref(st) if st is not None else None)
    return verdicts, st, n


def classify_lines_ex(buf, cap=None):
    """整份文本 -> (verdicts, labels, stats, n)，labels 为形态/原因标签。"""
    data = _as_bytes(buf)
    if cap is None:
        cap = max(1, len(data))
    verdicts = (ctypes.c_uint8 * cap)()
    labels = (ctypes.c_uint8 * cap)()
    st = NCStats()
    n = _LIB.nc_classify_lines_ex(data, len(data), verdicts, labels, cap,
                                  ctypes.byref(st))
    return verdicts, labels, st, n


def verdict_bytes(verdicts, n):
    """把 c_uint8 数组前 n 条拷成 bytes（便于 Python 侧对账）。"""
    return bytes(verdicts[:n])
