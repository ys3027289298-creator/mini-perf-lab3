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
_U32 = ctypes.c_uint

# 长串哈希的稳定函数句柄：先取句柄再设 argtypes。直接写
# ``_LIB.p3_hash_fnv_len.argtypes = ...`` 时，每次属性访问都会新建一个
# ctypes 函数对象，设置不会作用到后续调用拿到的新对象上。
_p3_hash_fnv_len = _LIB.p3_hash_fnv_len
_p3_hash_fnv_len.argtypes = [_CP, _SZ]
_p3_hash_fnv_len.restype = _U32

_p3_hash_fnv_batch = _LIB.p3_hash_fnv_batch
_p3_hash_fnv_batch.argtypes = [
    ctypes.POINTER(_CP), ctypes.POINTER(_SZ), ctypes.POINTER(_U32), _SZ,
]
_p3_hash_fnv_batch.restype = None

# 同一 C 符号的裸指针句柄：配合 PyUnicode_AsUTF8AndSize 取得的 str 内部
# UTF-8 指针，纯 ASCII（compact ascii 的内部缓冲就是字节序列）以及 CPython
# 已缓存 UTF-8 的 str 都不必再 encode 出一份等长拷贝。
_p3_hash_fnv_len_ptr = _LIB.p3_hash_fnv_len
_p3_hash_fnv_len_ptr.argtypes = [ctypes.c_void_p, _SZ]
_p3_hash_fnv_len_ptr.restype = _U32

try:
    _PyUnicode_AsUTF8AndSize = ctypes.pythonapi.PyUnicode_AsUTF8AndSize
    _PyUnicode_AsUTF8AndSize.argtypes = [
        ctypes.py_object, ctypes.POINTER(ctypes.c_ssize_t)]
    _PyUnicode_AsUTF8AndSize.restype = ctypes.c_void_p
except Exception:  # 极端环境拿不到 pythonapi 时，统一回退到 encode 路径
    _PyUnicode_AsUTF8AndSize = None

# FNV-1a 32 位常量；空串的哈希就是偏移基值。
FNV1A_OFFSET_BASIS_32 = 2166136261
FNV1A_PRIME_32 = 16777619
FNV1A_MASK_32 = 0xFFFFFFFF


def _hash_str(s):
    """str 的 FNV：优先零拷贝使用 CPython 的 UTF-8 缓冲指针 + O(1) 长度；
    拿不到指针时回退 ``s.encode()`` 再走 c_char_p 句柄。两条路径喂给
    C 核心的字节完全相同（PyUnicode_AsUTF8AndSize 与 encode('utf-8') 一致）。"""
    if _PyUnicode_AsUTF8AndSize is not None:
        size = ctypes.c_ssize_t(0)
        ptr = _PyUnicode_AsUTF8AndSize(s, ctypes.byref(size))
        if ptr:
            return _p3_hash_fnv_len_ptr(ptr, size.value)
    data = s.encode("utf-8")
    return _p3_hash_fnv_len(data, len(data))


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
    # 旧入口签名/结果不变。str 走零拷贝 UTF-8 指针快路径（或 encode 回退），
    # 长度显式传给单遍 C 核心；C 侧不再先 strlen 量长度。
    return _hash_str(s)


def hash_fnv_len(data):
    """长串索引路径的热入口：对字节串做单遍 FNV-1a 32 位。

    接受 bytes / bytearray / memoryview / str（str 按 UTF-8 语义，
    优先零拷贝指针路径）。长度由 Python 侧显式传给 C，核心只扫一遍字节：
    无 strlen 预扫、无随串长增长的算法堆分配。空串返回偏移基值 2166136261。
    """
    if isinstance(data, str):
        return _hash_str(data)
    if isinstance(data, bytearray):
        data = bytes(data)
    elif isinstance(data, memoryview):
        data = data.tobytes()
    if not isinstance(data, bytes):
        raise TypeError("hash_fnv_len 只接受 str/bytes/bytearray/memoryview")
    return _p3_hash_fnv_len(data, len(data))


def hash_fnv_batch(strings):
    """整批 FNV-1a：整批只发起一次 ctypes 调用，返回每条串的哈希列表。

    strings 为 str/bytes/bytearray 的可迭代对象。封送结构：
      入：每条串的指针数组 + 长度数组（字符串字节本身不复制，只传指针）；
      出：调用方持有的 uint32 结果数组，调用后直接读回。
    因此 N 条串（哪怕总载荷 1 MiB）也只有一次 FFI 跨越，而不是每条串一次；
    C 内每条串恰好扫描一遍，且零堆分配；三个数组的大小只取决于条数，
    与单条串长无关。空可迭代返回 []。
    """
    blobs = []
    for s in strings:
        if isinstance(s, str):
            blobs.append(s.encode("utf-8"))
        elif isinstance(s, bytes):
            blobs.append(s)
        else:
            blobs.append(bytes(s))
    n = len(blobs)
    if n == 0:
        return []
    ptrs = (ctypes.c_char_p * n)(*blobs)
    lens = (ctypes.c_size_t * n)(*[len(b) for b in blobs])
    outs = (ctypes.c_uint * n)()
    _p3_hash_fnv_batch(ptrs, lens, outs, n)
    return [int(outs[i]) for i in range(n)]


def bucket_fnv(s, nbuckets=1024):
    """服务端索引表 / 前端桶号：FNV 值对桶数取模，同串永远同桶。"""
    if not isinstance(nbuckets, int) or nbuckets <= 0:
        raise ValueError("nbuckets 必须是正整数")
    return hash_fnv_len(s) % nbuckets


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
