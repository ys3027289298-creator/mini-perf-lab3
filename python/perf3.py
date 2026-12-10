# -*- coding: utf-8 -*-
"""ctypes 绑定 + 可选 CPython 扩展高性能路径。

HTML 转义（本任务）：
  - perf3.escape_html(s) -> str：服务端渲染路径的主入口。
    优先加载编译扩展 _p3escape（python/_p3escape.c，单次调用直接走
    CPython C API + SSE2 内核，2400 字符约亚微秒）；扩展不存在时
    回退到本文件的 ctypes 实现 _escape_html_ctypes，那条路径严格
    「整串两次封送」：一次 s.encode() 进 C、一次 bytes.decode() 出 C，
    且只有一次 ctypes 调用。
  - perf3.escape_html_bytes(data) -> bytes：UTF-8/bytes 进、转义后
    的 UTF-8 bytes 出（数据库渲染表 / 对象存储形态），无特殊字符时
    原样返回同一对象。
  - perf3.unescape_html(s) -> str：四个实体的逆变换，用于往返对账。
"""
import ctypes
import importlib.machinery
import importlib.util
import os
import sysconfig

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
    # 整串恰好两次封送：
    #   1) s.encode()          —— Python str -> 原生字节（进 C 前唯一一次编码）
    #   2) buf.value.decode()  —— 原生字节 -> Python str（出 C 后唯一一次解码）
    # ctypes 调用本身只传指针，不复制字符串内容。
    # 用 bytes 直接初始化可写缓冲（C 的 p3_strrev 是原地反转），
    # 避免先建空缓冲再 .value= 赋值带来的第二次整串字节复制。
    data = s.encode()
    buf = ctypes.create_string_buffer(data, len(data) + 1)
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


# ---------------- HTML 转义 ----------------

# 新内核的 argtypes（长度显式，不依赖 NUL 结尾扫描）。
_LIB.p3_escape_html_n.argtypes = [_CP, _SZ, _CP, _SZ]
_LIB.p3_escape_html_n.restype = _SZ
_LIB.p3_escape_html_len_n.argtypes = [_CP, _SZ]
_LIB.p3_escape_html_len_n.restype = _SZ
_LIB.p3_escape_html_has_n.argtypes = [_CP, _SZ]
_LIB.p3_escape_html_has_n.restype = ctypes.c_int
_LIB.p3_escape_html_legacy.argtypes = [_CP, _CP, _SZ]
_LIB.p3_escape_html_legacy.restype = _SZ
_LIB.p3_unescape_html.argtypes = [_CP, _CP, _SZ]
_LIB.p3_unescape_html.restype = _SZ


def _escape_html_ctypes(s):
    """ctypes 回退路径：严格两次封送（encode 一次、decode 一次）。

    一次 ctypes 调用完成扫描+发射；输出缓冲按最坏展开上界 6*n+1
    分配（四个实体最长为 &quot; 6 字节），C 返回确切长度。
    输出长度等于输入长度当且仅当没有特殊字符，此时原样返回入参 str。
    """
    data = s.encode("utf-8")          # 封送 1：str -> UTF-8 字节
    n = len(data)
    cap = n * 6 + 1
    buf = ctypes.create_string_buffer(cap)
    out_n = _LIB.p3_escape_html_n(data, n, buf, cap)
    if out_n == n:
        return s                      # 无特殊字符：原样返回，不做输出封送
    return ctypes.string_at(ctypes.addressof(buf), out_n).decode("utf-8")  # 封送 2


def _escape_html_bytes_ctypes(data):
    """bytes 版 ctypes 路径：bytes 进、转义后 bytes 出。"""
    if isinstance(data, str):
        data = data.encode("utf-8")
    n = len(data)
    cap = n * 6 + 1
    buf = ctypes.create_string_buffer(cap)
    out_n = _LIB.p3_escape_html_n(data, n, buf, cap)
    return ctypes.string_at(ctypes.addressof(buf), out_n)


def unescape_html(s):
    """p3_escape_html 的逆变换：&amp; &lt; &gt; &quot; 还原为原字符。"""
    data = s.encode("utf-8")
    buf = ctypes.create_string_buffer(len(data) + 1)
    n = _LIB.p3_unescape_html(data, buf, len(data) + 1)
    return buf.raw[:n].decode("utf-8")


# ---- 高性能 CPython 扩展（make 时构建；缺失则退回 ctypes）----
_EXT = None
_EXT_TRIED = False


def _load_ext():
    """加载 build/<mode>/_p3escape<EXT_SUFFIX> 扩展；不存在返回 None。"""
    global _EXT, _EXT_TRIED
    if _EXT is not None:
        return _EXT
    if _EXT_TRIED:
        return None
    _EXT_TRIED = True
    suffix = sysconfig.get_config_var("EXT_SUFFIX") or ".so"
    candidates = [
        os.path.join(_ROOT, "build", "plain", "_p3escape" + suffix),
        os.path.join(_ROOT, "build", "asan", "_p3escape" + suffix),
        os.path.join(_ROOT, "build", "plain", "_p3escape.so"),
    ]
    for path in candidates:
        if not os.path.exists(path):
            continue
        try:
            loader = importlib.machinery.ExtensionFileLoader("_p3escape", path)
            spec = importlib.util.spec_from_file_location("_p3escape", path, loader=loader)
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
            _EXT = mod
            return _EXT
        except Exception:
            continue
    return None


def escape_html(s):
    """转义 HTML 四个特殊字符，返回新 str；无特殊字符时原样返回同一对象。

    优先走编译扩展（亚微秒级），扩展未构建时走 ctypes 两次封送路径。
    """
    ext = _load_ext()
    if ext is not None:
        return ext.escape_html_str(s)
    return _escape_html_ctypes(s)


def escape_html_bytes(data):
    """转义为 UTF-8 bytes（数据库渲染表 / 对象存储形态）。

    接受 str 或 bytes；bytes 输入且无特殊字符时原样返回同一 bytes 对象。
    """
    ext = _load_ext()
    if ext is not None:
        return ext.escape_html_bytes(data)
    return _escape_html_bytes_ctypes(data)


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
