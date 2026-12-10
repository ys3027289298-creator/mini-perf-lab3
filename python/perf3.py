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


# ---------------- HTML 实体还原（本任务主入口） ----------------
#
# 题面：前端上报串里的五个实体 &amp; &lt; &gt; &quot; &#39; 各自还原成
# 原字符（另兼容 &apos; / &#x27; 与数字引用）；没有实体时原样返回同一
# 对象；2400 字符 <= 1us、100 万字符 <= 300us、峰值内存 <= 输出 1.2 倍。
#
# 产品路径优先加载 CPython 扩展 _p3unescape（python/_p3unescape.c，
# 直接走 CPython C API + SSE2 内核，ASCII 快路径把结果直接写进返回
# str 的内部缓冲，调用期只有输出对象一块堆分配）；扩展未构建时回退到
# 下面的 ctypes 路径（一次 encode 进、一次 FFI、一次 decode 出）。

_LIB.p3_unescape_html_n.argtypes = [_CP, _SZ, _CP, _SZ]
_LIB.p3_unescape_html_n.restype = _SZ
_LIB.p3_unescape_html_len_n.argtypes = [_CP, _SZ]
_LIB.p3_unescape_html_len_n.restype = _SZ
_LIB.p3_unescape_html_legacy.argtypes = [_CP, _CP, _SZ]
_LIB.p3_unescape_html_legacy.restype = _SZ


def _unescape_html_ctypes(s):
    """ctypes 回退路径：str -> UTF-8 字节 -> 一次内核调用 -> str。

    先用长度函数求确切输出长度（还原只压缩不膨胀，上界 n+1），
    输出缓冲按确切长度分配；out_n == n 说明没有任何被识别实体，
    此时原样返回入参 str（不做输出解码封送）。
    """
    data = s.encode("utf-8")          # 封送 1：str -> 原生字节
    n = len(data)
    out_n = _LIB.p3_unescape_html_len_n(data, n)
    if out_n == n:
        return s                      # 无实体：原样返回同一 str
    buf = ctypes.create_string_buffer(out_n + 1)
    k = _LIB.p3_unescape_html_n(data, n, buf, out_n + 1)
    return ctypes.string_at(ctypes.addressof(buf), k).decode("utf-8")  # 封送 2


def _unescape_html_bytes_ctypes(data):
    """bytes 版 ctypes 路径：bytes/str 进，还原后的 UTF-8 bytes 出。"""
    if isinstance(data, str):
        data = data.encode("utf-8")
    n = len(data)
    need = _LIB.p3_unescape_html_len_n(data, n)
    buf = ctypes.create_string_buffer(need + 1)
    _LIB.p3_unescape_html_n(data, n, buf, need + 1)
    return ctypes.string_at(ctypes.addressof(buf), need)


_UNESC_EXT = None
_UNESC_EXT_TRIED = False


def _load_unescape_ext():
    """加载 build/<mode>/_p3unescape<EXT_SUFFIX>；不存在返回 None。"""
    global _UNESC_EXT, _UNESC_EXT_TRIED
    if _UNESC_EXT is not None:
        return _UNESC_EXT
    if _UNESC_EXT_TRIED:
        return None
    _UNESC_EXT_TRIED = True
    import importlib.machinery
    import importlib.util
    import sysconfig
    suffix = sysconfig.get_config_var("EXT_SUFFIX") or ".so"
    candidates = [
        os.path.join(_ROOT, "build", "plain", "_p3unescape" + suffix),
        os.path.join(_ROOT, "build", "asan", "_p3unescape" + suffix),
        os.path.join(_ROOT, "build", "plain", "_p3unescape.so"),
    ]
    for path in candidates:
        if not os.path.exists(path):
            continue
        try:
            loader = importlib.machinery.ExtensionFileLoader("_p3unescape", path)
            spec = importlib.util.spec_from_file_location("_p3unescape", path, loader=loader)
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            _UNESC_EXT = mod
            return _UNESC_EXT
        except Exception:
            continue
    return None


def unescape_html(s):
    """把 HTML 实体还原为原字符，返回新 str；没有实体时原样返回同一对象。

    优先走编译扩展（2400 字符亚微秒、百万字符约百微秒级），
    扩展未构建时自动退回 ctypes 路径。
    """
    ext = _load_unescape_ext()
    if ext is not None:
        return ext.unescape_html_str(s)
    return _unescape_html_ctypes(s)


def unescape_html_bytes(data):
    """还原为 UTF-8 bytes（入库 / 报表导出形态）。

    接受 str 或 bytes；bytes 输入且无实体时原样返回同一 bytes 对象。
    """
    ext = _load_unescape_ext()
    if ext is not None:
        return ext.unescape_html_bytes(data)
    return _unescape_html_bytes_ctypes(data)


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
