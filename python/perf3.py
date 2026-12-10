# -*- coding: utf-8 -*-
"""ctypes 绑定。"""
import ctypes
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

# ---- 按字节+长度处理的 Base64（src/p3_b64.c）----
_LIB.p3_b64_encode_bytes.argtypes = [ctypes.c_void_p, _SZ, ctypes.c_void_p, _SZ]
_LIB.p3_b64_encode_bytes.restype = _SZ
_LIB.p3_b64_encode_bound.argtypes = [_SZ]
_LIB.p3_b64_encode_bound.restype = _SZ
_LIB.p3_b64_decode_bytes.argtypes = [ctypes.c_void_p, _SZ, ctypes.c_void_p, _SZ]
_LIB.p3_b64_decode_bytes.restype = _SZ
_LIB.p3_b64_impl.restype = ctypes.c_char_p


def b64_bound(n):
    """n 字节输入对应 Base64 输出长度（不含 NUL），即 4*ceil(n/3)。"""
    return _LIB.p3_b64_encode_bound(n)


def b64_encode_into(src, buf):
    """把字节类对象 src 的 Base64 写入可写缓冲 buf，返回写入字符数。

    供批处理/复用缓冲用：一次 ctypes 调用，输出直接落在调用方给出的
    缓冲区里，不在 Python 侧再分配。需要最终 bytes/str 时用 b64()。
    """
    if isinstance(src, bytes):
        ptr = src                       # ctypes 直接接受 bytes，不做拷贝
    else:
        view = memoryview(src).cast("B")
        if view.readonly:               # 只读 memoryview：ctypes 只能先拷一份
            ptr = (ctypes.c_char * len(view)).from_buffer_copy(view)
        else:
            ptr = (ctypes.c_char * len(view)).from_buffer(view)
    n = _LIB.p3_b64_encode_bytes(ptr, len(src), buf, len(buf))
    return n


def b64_decode(data):
    """标准 Base64 字符串/字节 -> bytes。"""
    raw = data.encode() if isinstance(data, str) else bytes(data)
    buf = ctypes.create_string_buffer(max(3 * (len(raw) // 4), 1))
    n = _LIB.p3_b64_decode_bytes(raw, len(raw), buf, len(buf))
    if n == ctypes.c_size_t(-1).value:
        raise ValueError("不是合法的 Base64")
    return buf.raw[:n]


# ---- 高频路径：编译好的 CPython 扩展 ----
# 3600 字符的单次预算是 1 µs，ctypes 光调用开销就要 0.3–0.6 µs；
# 扩展里直接分配输出对象并写入，单次约 0.13 µs，且输出没有中间拷贝。
_EXT = None
_EXT_SUFFIX = sysconfig.get_config_var("EXT_SUFFIX") or ".so"
_EXT_PATHS = (
    os.path.join(_ROOT, "build", "plain", "_p3b64" + _EXT_SUFFIX),
    os.path.join(_ROOT, "build", "asan", "_p3b64" + _EXT_SUFFIX),
    os.path.join(_ROOT, "build", "plain", "_p3b64.so"),
    os.path.join(_ROOT, "build", "asan", "_p3b64.so"),
)


def _load_ext():
    global _EXT
    if _EXT is not None:
        return _EXT
    import importlib.machinery
    for path in _EXT_PATHS:
        if not os.path.exists(path):
            continue
        loader = importlib.machinery.ExtensionFileLoader("_p3b64", path)
        spec = importlib.util.spec_from_file_location("_p3b64", path, loader=loader)
        module = importlib.util.module_from_spec(spec)
        loader.exec_module(module)
        _EXT = module
        return _EXT
    return None


def b64(s):
    """标准 Base64 编码。

    str 进 str 出（按 UTF-8 字节编码），bytes/bytearray 进 bytes 出。
    优先走编译扩展；没有构建扩展时退回 C 库 + ctypes（慢一个量级）。
    """
    ext = _load_ext()
    if ext is not None:
        return ext.b64(s)
    raw = s.encode() if isinstance(s, str) else bytes(s)
    outlen = b64_bound(len(raw))
    buf = ctypes.create_string_buffer(outlen + 1)
    b64_encode_into(raw, buf)
    text = buf.raw[:outlen]
    return text.decode("ascii") if isinstance(s, str) else text


def b64_str(s):
    """str 专用快速路径（扩展不可用时与 b64 等价）。"""
    ext = _load_ext()
    if ext is not None:
        return ext.b64_str(s)
    return b64(s)


def b64_impl():
    """返回 C 库选中的内核名（avx512 / avx2 / scalar）。"""
    return _LIB.p3_b64_impl().decode()
