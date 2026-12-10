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

# ---- globfast：路由表通配匹配（段分解/锚定，C 热路径） ----
_LIB.p3_glob_match.argtypes = [_CP, _CP]
_LIB.p3_glob_match.restype = ctypes.c_int
_LIB.p3_gf_match.argtypes = [_CP, _CP]
_LIB.p3_gf_match.restype = ctypes.c_int
_LIB.p3_gf_match_n.argtypes = [_CP, _SZ, _CP, _SZ]
_LIB.p3_gf_match_n.restype = ctypes.c_int
_LIB.p3_gf_compile.argtypes = [_CP, ctypes.POINTER(ctypes.c_void_p)]
_LIB.p3_gf_compile.restype = ctypes.c_int
_LIB.p3_gf_free.argtypes = [ctypes.c_void_p]
_LIB.p3_gf_free.restype = None
_LIB.p3_gf_match_c.argtypes = [ctypes.c_void_p, _CP, _SZ]
_LIB.p3_gf_match_c.restype = ctypes.c_int
_LIB.p3_gf_bench_oneshot.argtypes = [_CP, _CP, _SZ]
_LIB.p3_gf_bench_oneshot.restype = ctypes.c_double
_LIB.p3_gf_bench_compiled.argtypes = [ctypes.c_void_p, _CP, _SZ, _SZ]
_LIB.p3_gf_bench_compiled.restype = ctypes.c_double
_LIB.p3_gf_version.argtypes = []
_LIB.p3_gf_version.restype = _CP
_LIB.p3_gf_route_first.argtypes = [
    ctypes.POINTER(ctypes.c_void_p), _SZ, _CP, _SZ]
_LIB.p3_gf_route_first.restype = _SZ


def glob_match(s, pat):
    """一次性 glob 匹配（C 段分解实现），返回 bool。语义同逐字符回溯。"""
    return bool(_LIB.p3_gf_match(s.encode("utf-8"), pat.encode("utf-8")))


def glob_match_legacy(s, pat):
    """仓库原 p3_glob_match 符号；现已转发到同一快速实现。"""
    return bool(_LIB.p3_glob_match(s.encode("utf-8"), pat.encode("utf-8")))


def glob_version():
    return _LIB.p3_gf_version().decode("utf-8")


class GlobPattern:
    """编译后的路由模式：模式只编译一次，请求逐条匹配（服务路径）。

    用法::

        with GlobPattern("/api/users/*") as g:
            ok = g.match("/api/users/123")
            stats = g.bench_ns("/api/users/" + "0" * 53)
    """

    def __init__(self, pat):
        if not isinstance(pat, str):
            raise TypeError("pat must be str")
        self.pat = pat
        self._h = ctypes.c_void_p()
        rc = _LIB.p3_gf_compile(pat.encode("utf-8"), ctypes.byref(self._h))
        if rc != 0 or not self._h.value:
            raise RuntimeError("p3_gf_compile 失败: %r" % pat)

    def match(self, s):
        b = s.encode("utf-8")
        return bool(_LIB.p3_gf_match_c(self._h, b, len(b)))

    def bench_ns(self, s, calls=50000, rounds=21):
        """C 热路径批量口径：每轮在 C 内重复 calls 次，返回 ns/次统计。

        不含 Python 循环与 ctypes 封送（单次 ctypes 调用约数百 ns，是绑定
        边界成本，不是匹配算法成本）。
        """
        b = s.encode("utf-8")
        n = len(b)
        vals = [_LIB.p3_gf_bench_compiled(self._h, b, n, calls) for _ in range(rounds)]
        vals.sort()
        return {
            "median_ns": vals[len(vals) // 2],
            "best_ns": vals[0],
            "worst_ns": vals[-1],
            "rounds": rounds,
            "calls_per_round": calls,
        }

    def close(self):
        if getattr(self, "_h", None) is not None and self._h.value:
            _LIB.p3_gf_free(self._h)
            self._h.value = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass


class RouteTable:
    """整张路由表：所有模式编译一次，请求在 C 内按顺序逐条比，一次 ctypes
    调用返回第一个命中的下标（等价于 Python 层 for 循环 + GlobPattern.match，
    但省去每路由一次封送）。"""

    def __init__(self, patterns):
        self.patterns = list(patterns)
        self.routes = [GlobPattern(p) for p in self.patterns]
        self._arr = (ctypes.c_void_p * len(self.routes))()
        for i, g in enumerate(self.routes):
            self._arr[i] = g._h.value

    def first_match_index(self, s):
        b = s.encode("utf-8")
        idx = _LIB.p3_gf_route_first(self._arr, len(self.routes), b, len(b))
        return None if idx == (1 << (8 * ctypes.sizeof(_SZ))) - 1 else int(idx)

    def match(self, s):
        return self.first_match_index(s) is not None

    def close(self):
        for g in self.routes:
            g.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()


def glob_bench_oneshot_ns(s, pat, calls=50000, rounds=21):
    """一次性入口的 C 批量口径统计（无需编译）。"""
    sb, pb = s.encode("utf-8"), pat.encode("utf-8")
    vals = [_LIB.p3_gf_bench_oneshot(sb, pb, calls) for _ in range(rounds)]
    vals.sort()
    return {"median_ns": vals[len(vals) // 2], "best_ns": vals[0],
            "worst_ns": vals[-1]}
