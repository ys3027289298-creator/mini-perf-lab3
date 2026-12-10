# -*- coding: utf-8 -*-
"""后缀判定的 ctypes 绑定与批量路由。

三条判定路径 + 一个参考实现：

* ``c-packed``  新批量路由：一万条 (hay, suffix) 先打成**一块**线格式请求
  （封送①进），底层只做**一次** ``p3_ew_batch_packed`` C 调用，结果写入
  一块 bytearray（封送②出）。C 内核 ``p3_ends_with_len`` 长度显式传入、
  只比末尾后缀，O(后缀长)，不扫描整串。
* ``c-scalar``  逐条调用新的显式长度内核 ``p3_ends_with_len``：每条一次
  ctypes 封送，但没有全串 strlen 扫描（用于隔离“封送成本”）。
* ``c-legacy``  题面旧路径：逐条 ``str.encode()`` + 调用仓库原有
  ``p3_ends_with``（内部对整串做 strlen，O(串长)），一万条一万次封送。
* ``py-char``   纯 Python 逐字符比较参考（正确性 oracle，不依赖
  ``str.endswith``）。

“两次封送”的计数口径与 bench/bench_suffix.py 的钩子一致：
``_marshal_in`` 一次（整批打包交入）、``_marshal_out`` 一次（结果缓冲交回）、
``_batch_call`` 一次（唯一的 C 调用）；旧路径对应 n 次 C 调用 / n 次封送。
"""
import ctypes
import os
import struct

_HERE = os.path.dirname(os.path.abspath(__file__))
_ROOT = os.path.dirname(_HERE)

_LIB = None
for cand in (os.environ.get("P3_LIB"),
             os.path.join(_ROOT, "build", "plain", "libperf3.so"),
             os.path.join(_ROOT, "build", "asan", "libperf3.so"),
             os.path.join(_ROOT, "libperf3.so")):
    if cand and os.path.exists(cand):
        _LIB = ctypes.CDLL(cand)
        break
if _LIB is None:
    raise RuntimeError("找不到 libperf3.so，先跑 make（或设置 P3_LIB）")

_CP = ctypes.c_char_p
_SZ = ctypes.c_size_t
_U8 = ctypes.c_uint8
_U8P = ctypes.POINTER(_U8)

# 旧路径：src/perf3.c 的 p3_ends_with（内部 p3_strlen 全串扫描）
_LIB.p3_ends_with.argtypes = [_CP, _CP]
_LIB.p3_ends_with.restype = ctypes.c_int

# 新标量内核：长度显式
_LIB.p3_ends_with_len.argtypes = [_CP, _SZ, _CP, _SZ]
_LIB.p3_ends_with_len.restype = ctypes.c_int

_LIB.p3_ew_kernel_name.argtypes = []
_LIB.p3_ew_kernel_name.restype = ctypes.c_char_p

# 批量打包 ABI：(req bytes, req_len, out u8*, out_cap) -> 匹配数
_batch_call = _LIB.p3_ew_batch_packed
_batch_call.argtypes = [_CP, _SZ, _U8P, _SZ]
_batch_call.restype = _SZ

_kernel_name = _LIB.p3_ew_kernel_name().decode("ascii")

# 路由注册表：前端 /api/routes 与服务端 route 字段共用。
# crossings/c_calls 是该路由的封送边界模型：批量路由为固定 2 次封送 / 1 次
# C 调用；逐条路由按 n 增长（"2n"/"n"）；纯 Python 路由不经过 C。
ROUTES = {
    "c-packed": {
        "id": "c-packed",
        "name": "C 批量打包路由",
        "model": "整批一块请求缓冲交入 + 一块结果缓冲交回，底层 1 次 C 调用",
        "crossings": 2,
        "c_calls": 1,
        "complexity": "O(Σ后缀长)，与串长无关",
        "fast": True,
    },
    "c-scalar": {
        "id": "c-scalar",
        "name": "C 显式长度逐条路由",
        "model": "每条一次 p3_ends_with_len 调用（无全串扫描，但有 n 次封送）",
        "crossings": "2n",
        "c_calls": "n",
        "complexity": "O(Σ后缀长) + n 次封送",
        "fast": False,
    },
    "c-legacy": {
        "id": "c-legacy",
        "name": "旧 C strlen 逐条路由",
        "model": "每条 encode + 一次 p3_ends_with + 整串 strlen 扫描（题面旧路径）",
        "crossings": "2n",
        "c_calls": "n",
        "complexity": "O(Σ串长) + n 次封送",
        "fast": False,
    },
    "py-char": {
        "id": "py-char",
        "name": "Python 逐字符参考路由",
        "model": "纯 Python 显式下标逐字符比较（正确性 oracle）",
        "crossings": 0,
        "c_calls": 0,
        "complexity": "O(Σ后缀长) Python 字节码",
        "fast": False,
    },
}
DEFAULT_ROUTE = "c-packed"


def kernel_name():
    return _kernel_name


def to_bytes(s):
    """str 按 UTF-8 编码（路由数据为 ASCII URL；C ABI 按字节+长度），bytes 原样。"""
    if isinstance(s, str):
        return s.encode("utf-8")
    if isinstance(s, (bytes, bytearray, memoryview)):
        return bytes(s)
    raise TypeError("haystack/suffix 必须是 str 或 bytes，得到 %r" % type(s))


def ends_with_oracle(hay, suffix):
    """逐字符（字节）比较参考实现：先比长度，再从末尾逐字节比。

    刻意不调用 str/bytes.endswith，作为“逐字符比”的独立 oracle。
    接受 str（按码位）或 bytes（按字节）；批量 C 路径统一走 UTF-8 字节，
    因此基准里使用 bytes 形态的用例与之严格同口径。
    """
    if len(suffix) > len(hay):
        return False
    off = len(hay) - len(suffix)
    for i in range(len(suffix)):
        if hay[off + i] != suffix[i]:
            return False
    return True


def ends_with_len(hay, suffix):
    """新标量 C 内核（显式长度）。单次 Python 调用仍含一次 ctypes 封送，
    50ns 的“判一次”门限度量的是 C 内核本身，见 tests/test_suffix_batch.c。"""
    hb, sb = to_bytes(hay), to_bytes(suffix)
    return int(_LIB.p3_ends_with_len(hb, len(hb), sb, len(sb)))


def ends_with_legacy(hay, suffix):
    """题面旧路径：原 p3_ends_with（内部全串 strlen），每次调用一次封送。"""
    hb, sb = to_bytes(hay), to_bytes(suffix)
    return int(_LIB.p3_ends_with(hb, sb))


def normalize_items(items):
    """把 (hay, suffix) 序列归一为 [(hb, sb), ...]，并校验形态。"""
    pairs = []
    for it in items:
        if not isinstance(it, (tuple, list)) or len(it) != 2:
            raise ValueError("每条记录必须是 (hay, suffix) 二元组")
        pairs.append((to_bytes(it[0]), to_bytes(it[1])))
    return pairs


def _marshal_in(pairs):
    """封送①（进）：整批打成一块小端线格式 bytes。

    线格式：u32 count；每条 u32 hlen + u32 slen + hay 字节 + suffix 字节。
    一万条记录只调用本函数一次、只产生一块请求缓冲。
    """
    buf = bytearray(4 + sum(8 + len(h) + len(s) for h, s in pairs))
    struct.pack_into("<I", buf, 0, len(pairs))
    off = 4
    for hb, sb in pairs:
        struct.pack_into("<II", buf, off, len(hb), len(sb))
        off += 8
        buf[off:off + len(hb)] = hb
        off += len(hb)
        buf[off:off + len(sb)] = sb
        off += len(sb)
    return bytes(buf)


def _marshal_out(out):
    """封送②（出）：C 直接写入的结果 bytearray，这里只做契约校验。"""
    if not isinstance(out, bytearray):
        raise TypeError("out 必须是 bytearray")
    return out


def run_batch(items, out=None):
    """整批后缀判定（c-packed 路由的核心 API）。

    返回 (results, matched)：results 是 bytearray（每项 0/1），
    matched 是全批 True 条数。整批恰好 1 次入封送、1 次出封送、1 次 C 调用。
    """
    pairs = normalize_items(items)
    n = len(pairs)
    req = _marshal_in(pairs)
    if n == 0:
        return bytearray(), 0
    if out is None:
        out = bytearray(n)
    if len(out) < n:
        raise ValueError("out 缓冲长度 %d < 批次 n=%d" % (len(out), n))
    _marshal_out(out)
    res_view = (_U8 * n).from_buffer(out)
    matched = int(_batch_call(req, len(req), res_view, n))
    return out, matched


def run_wire(req, out=None):
    """直接执行一块已打包的线格式请求（server 的 /api/suffix/wire 用）。

    与 run_batch 的区别：调用方已完成封送①的打包，本函数只做结果缓冲
    交接（封送②）与唯一一次 C 调用，适合二进制路由入口与极限计时。
    """
    if not isinstance(req, (bytes, bytearray, memoryview)):
        raise TypeError("req 必须是线格式 bytes")
    req = bytes(req)
    if len(req) < 4:
        raise ValueError("线格式请求不足 4 字节计数头")
    n = struct.unpack_from("<I", req, 0)[0]
    if n == 0:
        return bytearray(), 0
    if out is None:
        out = bytearray(n)
    if len(out) < n:
        raise ValueError("out 缓冲长度 %d < 批次 n=%d" % (len(out), n))
    _marshal_out(out)
    res_view = (_U8 * n).from_buffer(out)
    matched = int(_batch_call(req, len(req), res_view, n))
    return out, matched


def run_route(items, route=DEFAULT_ROUTE):
    """按命名路由跑一批，返回 dict：results(list[bool])、true_count、
    crossings 口径、以及各路由自己的计时由调用方负责。

    服务端与测试用它保证“每批走了哪条”由 route 字段显式记录。
    """
    if route not in ROUTES:
        raise ValueError("未知路由 %r，可选：%s" % (route, ", ".join(ROUTES)))
    items = list(items)
    n = len(items)

    if route == "c-packed":
        out, matched = run_batch(items)
        results = [bool(x) for x in out]
        crossings = {"marshal_in": 1, "marshal_out": 1, "c_calls": 1}
    elif route == "c-scalar":
        results = []
        for h, s in items:
            results.append(bool(ends_with_len(h, s)))
        matched = sum(results)
        crossings = {"marshal_in": n, "marshal_out": n, "c_calls": n}
    elif route == "c-legacy":
        results = []
        for h, s in items:
            results.append(bool(ends_with_legacy(h, s)))
        matched = sum(results)
        crossings = {"marshal_in": n, "marshal_out": n, "c_calls": n}
    elif route == "py-char":
        # oracle 直接在原始 str/bytes 上逐字符（字节）比较，与 C 路由的
        # UTF-8 字节口径在 ASCII 路由数据上严格一致。
        results = [ends_with_oracle(h, s) for h, s in items]
        matched = sum(results)
        crossings = {"marshal_in": 0, "marshal_out": 0, "c_calls": 0}
    else:  # pragma: no cover - 注册表已校验
        raise ValueError(route)

    return {
        "route": route,
        "route_name": ROUTES[route]["name"],
        "n": n,
        "results": results,
        "true_count": matched,
        "crossings": crossings,
    }
